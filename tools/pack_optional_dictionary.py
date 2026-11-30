"""Build the StudyBook TSV and retain entry/sense identity for generating study cards."""
import argparse
import csv
import hashlib
import io
import json
import sqlite3
import tarfile
from collections import defaultdict
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

from full_game import hira
from jlpt_supplement import LIST, read_index
from validate_full_game import read_story

ROOT = Path(__file__).resolve().parents[1]
RELEASE = 'https://github.com/tomoshi-app/tomoshi-dict-data/releases/tag/v2026-11-16'
SOURCE_SHA = '793d26a8963bff8b4dc39e83190d6f1608449f25aa5a8b5f9163c44e8c39b684'
DATABASE_SHA = '86d95f8f0760ce6cc8505c467c6b5613010a3ba8a0ea4c9e9427eb521f0e29bc'
JMDICT_RELEASE = 'https://github.com/scriptin/jmdict-simplified/releases/tag/3.6.2%2B20261109214828'
JMDICT_SHA = 'acf4beb64e7a0bb8f44b3aae9bf2b81cb0ecde462fb3679264ef66e92f25c04a'


def check_digest(path, expected):
    with path.open('rb') as source:
        if hashlib.file_digest(source, 'sha256').hexdigest() != expected:
            raise ValueError(f'Unexpected SHA-256 for {path.name}')


def wanted_forms():
    local = ROOT/'package/mahoyo-learning/local'
    story = (local/'story.dat').read_bytes()
    _, lexemes, _, _ = read_index((local/'word-index.dat').read_bytes(), hashlib.sha256(story).hexdigest())
    forms = {(base, hira(reading)) for base, reading, _ in lexemes}
    for _, _, cards in read_story(story):
        forms.update((w[2], hira(w[3])) for w in cards)
    return forms


def applicable(pair, spelling, kana, sense):
    term, _ = pair
    # The spelling must be attested in its original script. Only the reading key is normalized.
    if sense['appliesToKana'] != ['*'] and kana['text'] not in sense['appliesToKana']:
        return False
    allowed = set(spelling)
    for rule in (kana['appliesToKanji'], sense['appliesToKanji']):
        if rule != ['*']:
            allowed.intersection_update(rule)
    if term in spelling:
        return term in allowed
    return term == kana['text'] and (
        ((not spelling or not kana['appliesToKanji']) and sense['appliesToKanji'] == ['*']) or
        ('uk' in sense['misc'] and bool(allowed) and sense['appliesToKanji'] == ['*'])
    )


def priority(form):
    tags = form.get('priority', ())
    return (0 if any(t in ('ichi1','news1','spec1','gai1') for t in tags) else
            1 if tags else 2)


def collect(db, jmdict, wanted):
    by_reading = defaultdict(set)
    for term, reading in wanted:
        by_reading[reading].add(term)
    rows = defaultdict(dict)
    unmatched = set()
    with sqlite3.connect(db.resolve().as_uri()+'?mode=ro', uri=True) as conn, tarfile.open(jmdict) as archive:
        member = archive.getmember('jmdict-eng-3.6.2.json')
        for line in archive.extractfile(member):
            if line.startswith(b'"tags": '):
                tags = json.loads(line[len(b'"tags": '):].rstrip().rstrip(b','))
            if not line.startswith(b'{"id"'):
                continue
            entry = json.JSONDecoder().raw_decode(line.decode('utf8'))[0]
            spellings = {k['text'] for k in entry['kanji']}
            matches = [(term, hira(k['text']), k) for k in entry['kana']
                       for term in by_reading.get(hira(k['text']), set()) & (spellings | {k['text']})]
            if not matches:
                continue
            result = conn.execute("SELECT e.data,z.data FROM entries e LEFT JOIN zh_defs z ON e.id=z.entry_id AND z.locale='zh-CN' "
                                  "WHERE e.id=?", (entry['id'],)).fetchone()
            if not result:
                continue
            tomoshi = json.loads(result[0])
            zh = json.loads(result[1] or '{}')
            kanji = {k['text']: k for k in tomoshi['kanji']}
            kana = {k['text']: k for k in tomoshi['kana']}
            # Tomoshi omits sense-level writing/reading restrictions. Join by ID and
            # English glosses, since these snapshots can split, change or reorder senses.
            # Keep an unresolved primary sense empty, so later senses never replace it.
            source_english = [set(g['text'] for g in s['gloss']) for s in entry['sense']]
            english = [set(g['text'] for g in s['glosses'] if g['lang']=='eng') for s in tomoshi['senses']]
            if english == source_english:
                aligned = dict(enumerate(range(len(english))))
            else:
                matches_by_sense = []
                for sense, glosses in zip(entry['sense'], source_english, strict=True):
                    pos = {tags[t] for t in sense['partOfSpeech']}
                    exact = [i for i, g in enumerate(english) if g == glosses]
                    matches_by_sense.append(exact or [i for i,g in enumerate(english) if g & glosses and pos == set(tomoshi['senses'][i]['pos'])])
                aligned = {j: choices[0] for j, choices in enumerate(matches_by_sense)
                           if len(choices)==1 and sum(choices[0] in others for others in matches_by_sense)==1}
                if len(aligned) < len(source_english):
                    unmatched.add(entry['id'])
            for term, reading, k in matches:
                y = k['text']
                if 'sk' in k['tags'] or y not in kana or (term in spellings and term not in kanji):
                    continue
                restricted = kana[y]['restricted_to']
                if restricted and (set(restricted) != set(k['appliesToKanji'])):
                    continue
                rank = (priority(kanji.get(term, kana[y])), priority(kana[y]), not tomoshi['is_common'])
                for index, sense in enumerate(entry['sense']):
                    if not applicable((term, reading), spellings, k, sense):
                        continue
                    translations = zh.get('senses', {}).get(str(aligned.get(index)), {}).get('glosses', ())
                    gloss = '、'.join(' '.join(g['text'].split()) for g in translations if g['text'].strip())
                    # Keep an untranslated candidate visible to automatic selection.
                    ident = (entry['id'], index)
                    general = not (set(sense['misc']) - {'uk'} or sense['field'] or sense['dialect'] or sense['info'])
                    record = (rank, entry['id'], index, ','.join(sense['partOfSpeech']), gloss, int(general))
                    previous = rows[term,reading].get(ident)
                    if previous is None or rank < previous[0]:
                        rows[term,reading][ident] = record
    return rows, unmatched


def main(db, directory, jmdict):
    check_digest(db, DATABASE_SHA)
    check_digest(jmdict, JMDICT_SHA)
    rows, unmatched = collect(db, jmdict, wanted_forms())
    with LIST.open(encoding='utf8', newline='') as source:
        labels = {(r['term'],r['reading']) for r in csv.DictReader(source, delimiter='\t')}
    table = io.StringIO()
    study = io.StringIO()
    writer = csv.writer(table, delimiter='\t', lineterminator='\n', quoting=csv.QUOTE_NONE, quotechar=None)
    meta = csv.writer(study, delimiter='\t', lineterminator='\n', quoting=csv.QUOTE_NONE, quotechar=None)
    writer.writerow(('词条','读音','释义'))
    meta.writerow(('term','reading','entry','sense','pos','gloss','general'))
    pairs = gloss_rows = 0
    for pair, senses in sorted(rows.items()):
        seen = set()
        rank = {}
        for priority_rank, ident, *_ in senses.values():
            rank[ident] = min(rank.get(ident, priority_rank), priority_rank)
        for _, ident, index, pos, gloss, general in sorted(senses.values(), key=lambda r: (rank[r[1]],r[1],r[2])):
            if pair in labels:
                meta.writerow((*pair, ident, index, pos, gloss, general))
            if gloss and gloss not in seen:
                writer.writerow((*pair, gloss))
                seen.add(gloss)
                gloss_rows += 1
        pairs += bool(seen)
    readme = ('魔夜读本日中词典\n\n安装器自动启用此词典。此 ZIP 也可在读本的「词典」中导入。\n'
              '词形、词性与简体中文义项来自 Tomoshi (Y1Z) 的 entries、zh_defs 和 EDRDG 的 JMdict。\n'
              '按游戏中的词形、读音、义项适用范围筛选，保留 JMdict 的义项顺序。以 CC BY-SA 4.0 发布。\n'
              'https://creativecommons.org/licenses/by-sa/4.0/\n'+RELEASE+'\n'+JMDICT_RELEASE+'\n'
              'Tomoshi 压缩库 SHA-256 '+SOURCE_SHA+'\nJMdict 英语数据 SHA-256 '+JMDICT_SHA+'\n')
    out = ROOT/'dist/mahoyo-ja-zh-optional.zip'
    with ZipFile(out.with_suffix('.tmp'), 'w') as archive:
        for name, value in [('dictionary.tsv',table.getvalue()),('study-senses.tsv',study.getvalue()),
                            ('README.txt',readme),('LICENSE.md',(directory/'tomoshi-LICENSE.md').read_text('utf8')),
                            ('NOTICE.md',(directory/'tomoshi-NOTICE.md').read_text('utf8'))]:
            archive.writestr(ZipInfo(name,(2026,11,16,0,0,0)), value.encode('utf8'),
                             compress_type=ZIP_DEFLATED, compresslevel=9)
    out.with_suffix('.tmp').replace(out)
    print(f'{pairs} spelling-reading pairs; {gloss_rows} gloss rows; {len(unmatched)} entries with unaligned senses withheld')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('database', type=Path)
    p.add_argument('notices', type=Path)
    p.add_argument('jmdict', type=Path, help='pinned jmdict-eng-3.6.2+20261109214828.json.tgz')
    args = p.parse_args()
    main(args.database, args.notices, args.jmdict)
