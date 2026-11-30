"""Add study cards at exact word-index spans while keeping the released text and cards."""
import argparse
import csv
import hashlib
import io
import json
import re
import struct
from collections import Counter, defaultdict
from pathlib import Path
from zipfile import ZipFile

from full_game import CORPUS, NAMES, OUTPUT, ROOT, decode_japanese, hira, write_string
from reading_words import POS_NAMES
from validate_full_game import read_story, replaces_generic
from word_card_edits import read_edits


LIST = ROOT / 'data-prep/jlpt-supplement.tsv'
LEVELS = ('N1', 'N2', 'N3', 'N4')
KANA = re.compile(r'[ぁ-ゖァ-ヺーゝゞヽヾ]+')
SKIP = {'助詞', '助動詞', '接頭辞', '接尾辞', '補助記号', '空白', '記号'}


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def read_index(raw, story_hash):
    stream = io.BytesIO(raw)

    def count():
        return struct.unpack('<I', stream.read(4))[0]

    def string():
        return stream.read(2 * count()).decode('utf-16le')

    if stream.read(8) != b'MHLEX001' or string() != story_hash:
        raise ValueError('The word index does not match story.dat')
    header_end = stream.tell()
    lexemes = [(string(), string(), string()) for _ in range(count())]
    readings = [string() for _ in range(count())]
    rows = [[struct.unpack('<HHII', stream.read(12)) for _ in range(count())] for _ in range(count())]
    if stream.read(1):
        raise ValueError('Unexpected word index trailer')
    return header_end, lexemes, readings, rows


def refresh_list(open_anki, yomitan, lexemes):
    """Keep the source's pair-level labels. Yomitan's checked spelling takes precedence."""
    primary, fallback = defaultdict(set), defaultdict(set)
    for number in range(1, 6):
        with (yomitan / 'yomitan-jlpt-vocab' / f'term_meta_bank_{number}.json').open(encoding='utf8') as source:
            for form, _, meta in json.load(source):
                primary[form, hira(meta['reading'])].add(meta['frequency']['displayValue'])
        with (open_anki / 'src' / f'n{number}.csv').open(encoding='utf-8-sig', newline='') as source:
            for row in csv.DictReader(source):
                fallback[row['expression'].strip(), hira(row['reading'].strip())].add(f'N{number}')
    candidates = {(form, hira(kana)) for form, kana, pos in lexemes if pos not in SKIP}
    entries = []
    for form, kana in sorted(candidates):
        if not KANA.fullmatch(kana):
            continue
        levels = primary.get((form, kana)) or fallback.get((form, kana))
        if levels and len(levels) == 1 and (level := next(iter(levels))) in LEVELS:
            source = 'Yomitan JLPT' if (form, kana) in primary else 'Open Anki JLPT'
            entries.append((form, kana, level, source))
    with LIST.open('w', encoding='utf8', newline='') as target:
        writer = csv.writer(target, delimiter='\t', lineterminator='\n')
        writer.writerow(('term', 'reading', 'level', 'source'))
        writer.writerows(entries)
    print('Wrote', len(entries), 'JLPT labels on spellings/readings present in the word index')


def notes_from_deck():
    raw = (CORPUS / 'anki-jlpt-n1-n2.json').read_bytes()
    manifest = json.loads((CORPUS / 'manifest.json').read_text(encoding='utf8'))
    if sha(raw) != manifest['files']['anki-jlpt-n1-n2.json']:
        raise ValueError('Original N1/N2 deck failed its hash check')
    matches, editorial = defaultdict(list), defaultdict(list)
    for note in json.loads(raw):
        kana = hira(note['reading'].strip())
        if not KANA.fullmatch(kana) or not note['definition_zh'].strip():
            continue
        term = note['term']
        form = re.sub(r'\[[^\[\]]+\]$', '', term).strip()
        bucket = matches if term == form else editorial
        bucket[form, kana].append(note)
    for pair, values in editorial.items():
        matches.setdefault(pair, values)
    return {pair: values[0] for pair, values in matches.items() if len(values) == 1}


# Sudachi's broad POS must agree with the JMdict sense before the card can use it.
POS_TAGS = {
    '名詞': {'n', 'n-t', 'num', 'ctr', 'vs'}, '代名詞': {'pn'},
    '形容詞': {'adj-i', 'adj-ix'}, '形状詞': {'adj-na', 'adj-t'},
    '副詞': {'adv', 'adv-to'}, '接続詞': {'conj'}, '連体詞': {'adj-pn'},
    '感動詞': {'int'},
}


def matches_pos(tags, pos):
    if pos == '動詞':
        return any(tag.startswith(('v1','v2','v4','v5','vk','vs','vz','vn','vr')) or tag == 'aux-v'
                   for tag in tags)
    return not POS_TAGS.get(pos, set()).isdisjoint(tags)


def dictionary_definitions():
    # dictionary.tsv is for interactive lookup. It cannot distinguish homonymous entries.
    senses = defaultdict(lambda: defaultdict(list))
    with ZipFile(ROOT/'dist/mahoyo-ja-zh-optional.zip') as archive:
        with archive.open('study-senses.tsv') as source:
            for row in csv.DictReader(io.TextIOWrapper(source, encoding='utf8'), delimiter='\t', quoting=csv.QUOTE_NONE):
                pair = row['term'], row['reading']
                senses[pair][row['entry']].append((row['pos'].split(','),row['gloss'],int(row['sense']),row['general']=='1'))
    return senses


def select_definition(entries, pos):
    candidates = [[s for s in senses if matches_pos(s[0], pos)] for senses in entries.values()]
    candidates = [s for s in candidates if s]
    if len(candidates) != 1:
        return '', ('ambiguous entries' if candidates else 'no matching entry/POS')
    # Never promote a lesser sense because the primary translation is absent.
    primary, *later = candidates[0]
    if not primary[1]:
        return '', 'missing primary translation'
    glosses = [primary[1]]
    for _, gloss, _, general in later:
        short = '；'.join(gloss.split('；')[:2])
        if general and short and short not in glosses:
            glosses.append(short)
            if len(glosses) == 3:
                break
    return '／'.join(glosses), 'Tomoshi'


def reviewed_definition(base, kana, pos, key, start, left, right, prior_pos):
    # Reviewed against the novel and the corresponding Tomoshi senses. Sudachi tags
    # the hearsay そう as a noun and also does so for the repeated response at key 1332.
    if (base,kana,pos) == ('以上','いじょう','名詞'):
        # JMdict 1155120 includes suffix, noun, connective and closing-expression uses.
        if not prior_pos or left.endswith(('。','は')):
            return '名词', ('到此为止；以上就是全部。' if right.startswith(('、','だ。')) else '上述；以上所说的。')
        if (prior_pos in ('動詞','助動詞','形容詞') or left.endswith('である')) and not right.startswith('に'):
            return '名词', '接在谓语后：既然……；既已……。'
        if re.search(r'(半分|一定|[0-9０-９〇一二三四五六七八九十百千万]+(?:年(?:間)?|品|倍|時間|日|分|羽|回り|体|字|小節|工程|階建て|メートル)?)$', left):
            return '名词', '数量＋以上：不少于……；……及以上（包含该数量）。'
        return '名词', '达到或超过……；比……更……；再进一步。'
    if (base,kana,pos) == ('為','ため','名詞'):
        # JMdict 1157080; a negative verb before 為 can express either cause or purpose.
        if (key,start) in {(1651,41),(13825,40),(16832,46),(17614,10),(20637,20),(21213,74),(22160,10)}:
            return '名词', '因为……；由于……（表示原因）。'
        if right.startswith(('になる','になら')):
            return '名词', '对……有益；有好处。'
        return '名词', '为了……；为……着想（表示目的或受益者）。'
    if base in ('事','こと') and kana == 'こと' and pos == '名詞':
        if prior_pos in ('動詞','助動詞','形容詞') and right.startswith(('にする','にし','に決め')):
            return '名词', '动词＋ことにする：决定做（或不做）……。'
        return '名词', '事情；情况。接在动词或句子后，使其成为名词短语（做……这件事）。'
    if (base,kana,pos) == ('別','べつ','名詞') and right.startswith('に'):
        return '名词', '別に：另外；另行。与否定呼应时表示“并不特别……”，单独回答可指“没什么”。'
    if base in ('彼','彼女') and pos == '代名詞' and right.startswith('ら'):
        return '代词', ('彼ら：他们；也可指拟人化的动物等。' if base == '彼' else '彼女ら：她们。')
    if base == 'ただ' and pos == '接続詞':
        if left.rstrip('、').endswith('は') or re.match(r'[^。！？「」]{0,32}だけ[が。のだ]', right):
            return '副词', '只；仅仅（限定范围）。'
        return '接续词／副词', '引出转折时表示“不过、只是”；限定范围时表示“仅仅、只”。'
    if base == 'ただ' and right.startswith('でさえ'):
        return POS_NAMES[pos], 'ただでさえ：本来就……；即使在平时也……。'
    if base == 'ただ' and pos == '名詞' and right.startswith('の'):
        return '名词', 'ただの：普通的；只不过是……。'
    if base == 'サンキュー' and pos == '名詞':
        return '感叹词', '谢谢；多谢。'
    if base == 'ハマる' and (key,start) == (23549,56):
        return '动词', '迷上；沉迷于；上瘾。'
    if base != kana:
        return None
    if base == 'たしか' and pos == '副詞':
        return '副词', '如果没记错；大概是。'
    if base == 'たしか' and pos == '形状詞':
        return '形容动词', '确实；可靠；有把握。'
    if base == 'いや' and pos == '感動詞':
        return '感叹词', '不；不是；哎呀（用来否定、更正或表示惊讶）。'
    if base == 'いや' and pos == '形状詞':
        return '形容动词', '讨厌；不愿意。'
    if base == 'そう':
        if pos == '副詞':
            return '副词', '那样；如此。用于应答时表示“是的、没错”。'
        if pos == '形状詞':
            return '助动词', '看起来……；好像要……（表示样态）。'
        if pos == '名詞' and (key,start) == (1332,6):
            return '副词', '那样；正是如此。'
        if pos == '名詞':
            return '助动词', '听说……；据说……（转述他人的话）。'
    if base == 'あんな' and pos in ('連体詞','形状詞'):
        if right.startswith('に'):
            return '副词用法', '那么；那般（あんなに，表示程度）。'
        return '连体词', '那样的；那种。'
    if base == 'せい' and pos == '名詞':
        if left.endswith('気の'):
            return '名词', '気のせい：错觉；自己多心了。'
        return '名词', '缘故；原因（多指导致坏结果的原因）；过错。'
    if base == 'しまう' and pos == '動詞' and key in {2760,5289,5486,9036,13336,22981} and not left.endswith(('て','で')):
        return '感叹用法', '糟了！坏了！（しまった，发现失误时脱口而出。）'
    if base == 'くれる' and pos == '動詞':
        if left.endswith(('てお','でお','ては','では','て、')):
            return '补助动词', '（接て形）别人为我或我方做……；请求时表示“请……”。'
        if left.endswith('目も'):
            return '动词', '目もくれず：连看都不看一眼。'
        if right.startswith('てやる'):
            return '动词', '给对方（くれてやる，带居高临下的语气）。'
    if base == 'あげる' and pos == '動詞':
        if re.search(r'(声(を|ひとつ)?|悲鳴(を|ひとつ)|鳴を|遠吠えを|うなりを|軋みを|喝采を|ブーイングを)$',left):
            return '动词', '发出（声音、叫喊等）。'
        if re.search(r'(視線|顔|手|腕|翼|アゴ|袖)(を|も)$', left):
            return '动词', '抬起；举起（脸、手、视线等）。'
        if left.endswith('音を'):
            return '动词', '音をあげる：叫苦；撑不住而认输。'
        if left.endswith('腰を'):
            return '动词', '腰をあげる：起身。'
        if left.endswith('家に'):
            return '动词', '请进家里；让人进屋。'
    if base in ('しまう','あげる','くれる') and pos == '動詞':
        if left.endswith(('て','で')):
            return '补助动词', {
                'しまう':'（接て形）做完；也表示不由得做了、做了令人遗憾的事。',
                'あげる':'（接て形）为别人做……。',
                'くれる':'（接て形）别人为我或我方做……。',
            }[base]
        return '动词', {
            'しまう':'收起；放好；结束。',
            'あげる':'给；赠与。也可表示举起、抬高或发出（声音）。',
            'くれる':'给我或我方；给予。',
        }[base]
    return None




def build(index, words_path, audit_path=None):
    raw = words_path.read_bytes()
    old_hash = sha(raw)
    index_raw = index.read_bytes()
    header_end, lexemes, readings, token_rows = read_index(index_raw, old_hash)
    prov_path = words_path.with_name('provenance.json')
    provenance = json.loads(prov_path.read_text(encoding='utf8'))
    if provenance['sha256'] != old_hash or 'jlpt_supplement_sha256' in provenance:
        raise ValueError('Regenerate the base story and word index before applying the supplement')
    with LIST.open(encoding='utf8', newline='') as source:
        labels = {(row['term'], row['reading']): (row['level'], row['source'])
                  for row in csv.DictReader(source, delimiter='\t')}
    deck, definitions = notes_from_deck(), dictionary_definitions()
    overrides = json.loads((ROOT/'data-prep/reading-overrides.json').read_text(encoding='utf8'))
    protected_terms = set(overrides['names']) | set(overrides['words']) | set(overrides['authored_cards'])
    selection = Counter()
    withheld = Counter()
    replaced = removed_lemmas = 0
    previous_edits = {key: [edit['old'][:2] for edit in edits if 'old' in edit]
                      for key, edits in read_edits().items()}
    annotated = Counter()
    surfaces = set()
    added = Counter()
    already = defaultdict(set)
    missing = defaultdict(Counter)
    examples = defaultdict(list)
    unavailable = defaultdict(set)
    out = io.BytesIO()
    out.write(b'MHJL0002')
    out.write(struct.pack('<I', len(token_rows)))
    for key, ((ja, zh, previous), tokens) in enumerate(zip(read_story(raw), token_rows, strict=True)):
        body, _ = decode_japanese(ja)
        units = body.encode('utf-16le')
        protected = [(len(body[:m.start()].encode('utf-16le'))//2, len(body[:m.end()].encode('utf-16le'))//2)
                     for m in NAMES.finditer(body)] + previous_edits.get(key, [])
        reviewed_terms = protected_terms | overrides['by_key'].get(str(key), {}).keys()
        additions = []
        replaced_words = set()
        pos_at_end = {end: lexemes[word_id][2] for _,end,word_id,_ in tokens}
        for start, end, word_id, reading_id in tokens:
            base, kana, pos = lexemes[word_id]
            pair = base, hira(kana)
            if pos in SKIP or not KANA.fullmatch(kana):
                continue
            note = deck.get(pair)
            if not note and pair not in labels:
                continue
            level, source = ('/'.join(note['levels']), 'original deck') if note else labels[pair]
            if level not in LEVELS:
                continue
            overlaps = [w for w in previous if start < w[1] and w[0] < end]
            if any(w[6] in ('N1', 'N2', 'N3', 'N4') for w in overlaps):
                already[level].add(pair)
                continue
            # Keep reviewed words, names, ruby spans and complete compound readings.
            if any(start < right and left < end for left, right in protected):
                continue
            reading = readings[reading_id]
            if not KANA.fullmatch(reading) or any(
                w[6] != '补注' or w[:2] != (start, end) or hira(w[3]) != hira(reading) for w in overlaps
            ):
                continue
            surface = units[2*start:2*end].decode('utf-16le')
            inflects = pos in ('動詞', '形容詞')
            if surface != base and not inflects:
                continue
            right = units[2*end:].decode('utf-16le')
            left = units[:2*start].decode('utf-16le')
            reason = ''
            if (base == 'アッ' and right.startswith('ちゃん')) or (base == 'ブル' and right.startswith('っと')):
                reason = 'nickname or partial mimetic'
            if ((base == 'くれる' and (left.endswith('途方に') or (key,start) in {(4455,27),(7092,2)})) or
                    (base == 'しまう' and (key,start) == (2364,12))):
                reason = 'different lemma in context'
            if base == 'せい' and (right.startswith(('いっぱい','せい')) or left.endswith('せい')):
                reason = 'partial word: せいいっぱい or せいせい'
            if base == 'こと' and (key,start) in {(4986,16),(12591,25),(12591,29),(14447,51),(16111,40)}:
                reason = 'sentence-final particle'
            if reason:
                missing[level][pair] += 1
                unavailable[level].add((pair,pos,reason))
                withheld[reason] += 1
                continue
            if surface in reviewed_terms:
                continue
            missing[level][pair] += 1
            word_pos = note['part_of_speech'] if note else POS_NAMES.get(pos, '')
            if note:
                meaning, origin = note['definition_zh'].strip(), 'original deck'
            else:
                reviewed = reviewed_definition(base, pair[1], pos, key, start, left, right, pos_at_end.get(start, ''))
                if reviewed:
                    word_pos, meaning = reviewed
                    origin = 'reviewed Chinese'
                else:
                    meaning, origin = select_definition(definitions.get(pair, {}), pos)
            if not meaning:
                unavailable[level].add((pair,pos,origin))
                withheld[origin] += 1
                continue
            pitch = note['pitch'] if note and surface == base else ''
            if surface != base:
                meaning = f'辞書形：{base}（{kana}）\n' + meaning
            card = (start, end, surface, reading, word_pos, meaning, level, pitch)
            if any(not replaces_generic(card, w) for w in overlaps):
                unavailable[level].add((pair,pos,'protected existing card'))
                withheld['protected existing card'] += 1
                continue
            replaced_words.update(overlaps)
            selection[origin] += 1
            additions.append(card)
            added[level] += 1
            if len(examples[pair]) < 3:
                examples[pair].append((key, start, end, surface, level, source))
        replaced += len(replaced_words)
        removed_lemmas += sum(bool(w[5]) for w in replaced_words)
        words = additions + [w for w in previous if w not in replaced_words]
        out.write(struct.pack('<I', key))
        write_string(out, ja)
        write_string(out, zh)
        out.write(struct.pack('<I', len(words)))
        for start, end, *fields in words:
            out.write(struct.pack('<II', start, end))
            for field in fields:
                write_string(out, field)
            annotated[fields[-2]] += 1
            if fields[-2] != '原作':
                surfaces.add(fields[0])
    result = out.getvalue()
    if len(result) > 16 * 1024 * 1024:
        raise ValueError('The updated story exceeds the native reader size limit')
    new_hash = sha(result)
    provenance.update(sha256=new_hash, bytes=len(result), annotations=dict(annotated),
                      distinct_study_surfaces=len(surfaces),
                      jlpt_supplement_sha256=sha(LIST.read_bytes()), jlpt_supplement_cards=dict(added),
                      jlpt_dictionary_sha256=sha((ROOT/'dist/mahoyo-ja-zh-optional.zip').read_bytes()),
                      jlpt_replaced_reading_cards=replaced,
                      supplemental_lemmas=provenance['supplemental_lemmas']-removed_lemmas)
    buffer = io.BytesIO()
    buffer.write(b'MHLEX001')
    write_string(buffer, new_hash)
    buffer.write(index_raw[header_end:])
    words_path.write_bytes(result)
    index.write_bytes(buffer.getvalue())
    prov_path.write_text(json.dumps(provenance, ensure_ascii=False, indent=2)+'\n', encoding='utf8', newline='\n')
    summary = {}
    for level in LEVELS:
        filled = {pair for pair, hits in examples.items() if hits[0][4] == level}
        summary[level] = dict(already_assigned_pairs=len(already[level]), uncovered_pairs=len(missing[level]),
                              added_pairs=len(filled), first_full_card_pairs=len(filled - already[level]),
                              added_cards=added[level], missing_chinese_pairs=len({pair for pair,_,reason in unavailable[level]
                                                         if reason in ('ambiguous entries','no matching entry/POS','missing primary translation')} - filled),
                              withheld_pairs=len(set(missing[level]) - filled))
    print(json.dumps(summary, ensure_ascii=False))
    if audit_path:
        rows = []
        for level in LEVELS:
            for (term, reading), count in missing[level].most_common():
                pair = term, reading
                rows.append(dict(term=term, reading=reading, level=level, candidate_occurrences=count,
                                 examples=examples[pair], has_chinese=bool(examples[pair]),
                                 withheld=[dict(pos=pos,reason=reason) for bad,pos,reason in sorted(unavailable[level])
                                           if bad == pair]))
        audit_path.write_text(json.dumps(dict(summary=summary, sources=selection, withheld=withheld, replaced_reading_cards=replaced, words=rows), ensure_ascii=False, indent=2)+'\n', encoding='utf8', newline='\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--refresh-list', nargs=2, metavar=('OPEN_ANKI', 'YOMITAN'), type=Path)
    parser.add_argument('--audit', type=Path)
    args = parser.parse_args()
    story, index = OUTPUT/'story.dat', OUTPUT/'word-index.dat'
    if args.refresh_list:
        _, lexemes, _, _ = read_index(index.read_bytes(), sha(story.read_bytes()))
        refresh_list(*args.refresh_list, lexemes)
    else:
        build(index, story, args.audit)
