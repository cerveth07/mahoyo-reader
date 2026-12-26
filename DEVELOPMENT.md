# 从源码构建《魔夜读本》

## 用玩家发布包重编

在 Windows x64 上准备 Python 3.12、Zig 0.13.0 和 .NET Framework 4.8。系统自带的 Windows PowerShell 5.1 用于读取安装器的托管资源。将 v1.2 或 [v1.1 玩家 ZIP](https://github.com/cerveth07/mahoyo-reader/releases/tag/v1.1) 保存在源码目录外，在仓库根目录运行以下命令。示例假定 Zig 和 Python 已在 PATH 中，下载文件在仓库的上一级。

```powershell
.\build-package.ps1 -ZigPath (Get-Command zig.exe).Source -Python (Get-Command python.exe).Source -PlayerZip '..\Mahoyo-Reader-Windows-Full.zip'
```

脚本先从 ZIP 取出剧情数据、词索引、字体和词典，按 `corpus/release-data.json` 逐个核对 SHA-256。随后从本仓库的 C++ 和 C# 源码编译游戏内读本、学习窗口和图形安装器。此方式可以在没有安装游戏、EBWin4 或 Sudachi 的电脑上构建。最终玩家 ZIP 位于 `dist/魔夜读本-Windows全游戏版.zip`。

## 测试

CG 小字的文本、日文区域和坐标见 `data-prep/cg-captions.json`。构建会检查每条中文小字是否可以用随包字体装入标定区域。准备了本机原图的 BGRA 测试夹具时，可从项目根目录运行 `build/fp_regression.exe --cg-frames <夹具目录>`，检查其在 D3D9 离屏场景中的位置、淡出和语种。每个夹具先写宽、高、日语区域高度三项小端 uint32，再写逐行 BGRA 像素。 完整 MZP 夹具使用游戏实际上传的图像坐标，准备解码原图时需去除外圈一像素。开场纸条用例还会按 Steam 版的尺寸填充上传纹理。分块回归使用 img2261 左右两块 512×256 夹具，左块从解码原图 x=0 取样，右块从 x=510 取样。

构建命令会运行 GDI、原生数据、D3D9 离屏阅读帧及 StudyBook 回归。D3D9 测试需要 Windows 图形会话。全量数据解码覆盖 24,134 条剧情记录。读本测试覆盖查词、收藏、批注、导出和随附小学馆辞书。

测试安装器时，把下面的路径换成自己持有的受支持 `WoH.exe`，在 Windows PowerShell 运行。脚本把主程序复制到临时测试目录，安装和卸载只在副本中进行。可用 `-Evidence` 指定证据目录。只有一个版本时可省略 `-OtherGameExe`，这会跳过跨版本升级测试。

```powershell
.\installer-tests\Test-SetupWindow.ps1 -GameExe '游戏副本\WoH.exe'
.\installer-tests\Test-Installer.ps1 -GameExe '游戏副本\WoH.exe' -OtherGameExe '另一版本\WoH.exe'
$probe = (Resolve-Path .\build\fp_regression.exe).Path
Push-Location '游戏副本'
try { & $probe --check-game-build } finally { Pop-Location }
```

两版的引擎指纹与绘制位置在 `native/mod.cpp`。安装脚本和原生代码都先校验文件布局，排除 PE 时间戳、校验和、证书表及固定范围内的资源内容，再比对 SHA-256。安装记录中的 `game_sha256` 以该构建的原始文件为准。新增版本时须同时核对安装、卸载、图形安装器与运行时的版本表，实机核验文字布局、绘制调用和交互。不能根据相似的文件名或单个函数特征认定兼容。

在已安装读本的游戏目录运行 `& $probe --check-notebook` 可只读检查现有生词本能否与本地剧情数据匹配。程序只显示生词数和命中剧情数。可选的字体生成工具用 `python installer-tests/test_font_archive.py '游戏目录\data00100.hfa'` 测试，覆盖无关页面更新、必需页面损坏、越界、缺失和重名。常规安装直接使用随包的 Noto 字体。

## 维护学习数据

正常构建在生成剧情和词索引后运行 `tools/jlpt_supplement.py`，按 `data-prep/jlpt-supplement.tsv` 为对齐的词形和读音补卡。源卡和审核后的词界有优先权。补充词表的代码、上游快照和许可见 [JLPT 数据署名](licenses/JLPT-supplement.md)。如需从上游重建分级表，在补收前的基础语料和词索引准备完成后运行 `python tools/jlpt_supplement.py --refresh-list <Open Anki JLPT 检出> <Yomitan JLPT 检出>`。可用 `--audit <JSON 路径>` 输出本次覆盖检查。

只修改程序时，使用玩家发布包即可。需要重新生成语料或调整词条时，按 `corpus/manifest.json` 确认输入的数据版本。三份完整原始输入放在本机的 `corpus/steam-ja.ctd`、`corpus/sumisora-steam-zh.txt`、`corpus/anki-jlpt-n1-n2.json`。分句、读音和词卡的编辑数据在 `layout-audit/manual-plans.json` 和 `data-prep/` 中。

安装 `requirements-build.txt` 中固定版本的 Sudachi 依赖。将 Noto Serif SC Medium 放入 `assets/fonts/NotoSerifSC-Medium.ttf`，将读本内置辞书放入 `assets/dictionaries/shogakukan.zip`，将该版本的 Tomoshi 词典放入 `dist/mahoyo-ja-zh-optional.zip`。这些发布数据可以从同版玩家 ZIP 内的安装器取得。准备好原始输入后，在构建命令中省略 `-PlayerZip`，即可重建语料和词索引，并逐键与原表比对。

重建小学馆索引使用 `tools/pack_shogakukan.py <CATALOG路径> --ebwin <EBWin4.exe路径>`。该工具校验四个辞书原文件，保留其原始字节，再生成读本离线使用的查词索引。准备补收前的正文和词索引后，运行 `python tools/pack_optional_dictionary.py <Tomoshi SQLite> <Tomoshi 许可文件目录> <JMdict 英语数据 .tgz>` 重建 Tomoshi 词典。JMdict 使用 [2026-11-09 固定快照](https://github.com/scriptin/jmdict-simplified/releases/tag/3.6.2%2B20261109214828)。脚本会核对两个数据文件的 SHA-256。学习数据随 MOD 分发，各项素材的版权及许可见玩家 ZIP 中的 `license-research.md`。
