# 複数PCでの開発手順

このプロジェクトは複数のPC(自宅PC・別PC・クラウドのLinux検証環境)で開発する。
食い違いの原因はほぼ全て「pushし忘れ」と「PC固有の絶対パス」なので、その2点を仕組みで防ぐ。

## 鉄則

1. **作業を始める前に必ず同期する。**
   - Windows: `.\scripts\sync.ps1`
   - Linux / macOS: `./scripts/sync.sh`
   - 他担当の未コミット変更は取り込み、退避コミット、破棄をしない。
     現在の開発ブランチから分離worktreeを使い、安全な作業ツリーだけ同期する。
2. **そのPC・環境を離れる前に必ずコミットしてpushする。** 未コミットのまま別PCで作業すると、
   後から手作業のマージが必要になる(実際に2026-08-29に発生した)。
3. **mainは常にグリーンに保つ。** mainへのpushはCI(`.github/workflows/windows-build.yml`)を起動し、
   `ci-latest` タグの配布zip(開発ツールの無いPCが使う唯一の入手経路)を直接更新する。
   Windows実機かCIで未検証の大きな変更はブランチに置く。
3. **PC固有のパスをリポジトリに書かない。** Qtやvcpkgの場所は環境変数か `local.cmake` で渡す。
4. **ビルドディレクトリは共有しない。** `build*/` と `out/` は `.gitignore` 済み。

## 自宅・学校・補助PCでの作業分担

自宅PCは依頼の整理、担当割当、成果の照合を行う。学校PCはCADの主開発、共通開発ブランチへの統合、Windows全体試験、正式公開を行う。補助PCは分担で早く終わる場合に小規模な再現や独立した回帰確認を受け持つ。共有部分を変更する担当は一意にし、補助PCでコード変更が必要なときは作業範囲と専用ブランチを決める。

自宅PCが離席・切断中のときは学校PCが調整を引き継ぎ、受領済みの作業を続ける。学校PCにも接続できないときは、手元で再現や独立した変更を進め、共有ブランチへの統合は学校PCに引き渡す。自宅PCが復帰したら、学校PCで進んだ作業と採用中の依頼を照合してから調整を戻す。

オーナー本人の指示はどのPCから届いても受け付ける。差替えの対象が明示された場合は、置き換える依頼と新しい改訂番号を記録する。出所や受領が確認できない指示は、既存の共有作業に反映する前に照合する。確認と並行して独立した作業を続ける。

### 依頼と結果の照合

- 依頼にはID、改訂番号、試行番号、担当、書込み範囲、入力のSHA-256、想定する試験と出力先を記録する。ビルド済み版での試験はEXEのSHA-256、ソースからビルドする依頼は基点コミットを併記する。
- 受領票には依頼データ全体のSHA-256と入力を照合した結果を記録する。送信、受領、着手、報告、採用は別の出来事として扱う。
- 成果物には依頼と同じ版・試行番号、元入力が維持されたこと、実行した試験、証拠ファイルのハッシュを付ける。古い版で観測した失敗は再現記録に使える。新しい修正の合否には、修正版で実行した結果を使う。
- Gitはソースの正本とする。非公開モデルと成果は既存の私用共有で受け渡し、ファイルのハッシュを照合してから受領する。各PCは自分の記録だけを追記する。同じファイルの上書きと、共有フォルダを使った排他制御は避ける。
- 一つのPCではGUI検証や計時の実行枠を一つにする。正式公開前に、統合後のコードと配布物を [Windowsの正式検証手順](development/verification-workflow.md) で照合する。

```text
python scripts/coordination/coordination_guard.py check-plan <計画.json>
python scripts/coordination/coordination_guard.py check-inputs <依頼.json> <入力フォルダ> --exe <確認するEXE>
python scripts/coordination/coordination_guard.py check-report <計画.json> <受領票.json> <結果票.json> --evidence-root <証拠フォルダ>
python -m unittest discover -s scripts/coordination -p "test_*.py"
```

検査器はPython 3.11以降で、計画の重複、対象の版、試験の網羅、証拠の実バイトを読み取り専用で照合する。CAD操作と全体検証は既存の入口から行う。入力がビルド済み版の依頼のときに `--exe` を指定する。[記入例](../scripts/coordination/plan.example.json) のファイル名と値は実際の依頼に合わせる。

### 不要な生成物の整理

作業の開始時、成果の採用後、新しい正式版の配置確認後、または引継ぎ前に不要物を確認する。原本、制作中のデータ、復旧ファイル、比較に必要な版、唯一の成果、参照中のEXE・DLLを保護する。リンク先や使用中のファイルを照合できない場合は、そのフォルダを後回しにする。共有の整理は調整役が対象を取りまとめ、学校PCで所有範囲と実パスを照合して行う。自動承認で保留された項目は記録し、別のPCからの再実行を避ける。

## 環境の違いをどう吸収しているか

| 対象 | 解決方法 |
| --- | --- |
| vcpkg (Open CASCADE) | `VCPKG_ROOT` → `%USERPROFILE%\vcpkg` → `$HOME/vcpkg` → `C:\vcpkg` → `/opt/vcpkg` の順に自動検出 |
| Qt 6 | `KACHACAD_QT_ROOT` → `QT_ROOT_DIR` → `C:\Qt\6.*\msvc*_64` / `/opt/qt6` などを新しい順に自動検出 |
| 生成器・ビルド先 | `CMakePresets.json` のプリセット(`windows-msvc` / `linux` / `*-core`) |
| 改行コード | `.gitattributes` でLFに統一。`.ps1` `.cmd` `.bat` だけCRLF |
| そのPCだけの設定 | リポジトリ直下の `local.cmake`(gitignore済み) |

自動検出が外れる場合だけ、そのPCで環境変数を設定する。

```powershell
# Windows (そのPCで1回)
setx KACHACAD_QT_ROOT "C:\Qt\6.9.2\msvc2022_64"
setx VCPKG_ROOT "%USERPROFILE%\vcpkg"
```

```bash
# Linux / macOS (~/.bashrc など)
export KACHACAD_QT_ROOT=/opt/qt6
export VCPKG_ROOT="$HOME/vcpkg"
```

それでも足りない場合は `local.cmake` を作る(gitには入らない)。

```cmake
# local.cmake の例
set(KACHACAD_QT_ROOT "D:/Qt/6.9.2/msvc2022_64")
set(KACHACAD_VCPKG_ROOT "D:/vcpkg")
```

## PCの種類ごとの使い方

### 開発ツールが揃っているPC(Qt + OCCT + MSVC)

```powershell
.\scripts\sync.ps1
.\scripts\check.ps1          # 構成→ビルド→テスト
.\scripts\run-cad.ps1        # 起動して動作確認
```

### 開発ツールが無いPC

ローカルビルドはしない。GitHub Actions(`.github/workflows/windows-build.yml`)が
`main` へのpushごとにWindows版をビルドし、`ci-latest` タグに
`kachakachaCAD-windows-x64.zip` を公開する。これを展開して起動する。

### Linux / クラウド検証環境

```bash
./scripts/doctor.sh
./scripts/check.sh linux-core   # 依存を入れずコアとテストだけ(数分)
./scripts/check.sh linux        # Qt/OCCTがある場合はフルビルド
```

Qt / OCCT のソースビルド手順は `docs/linux-build.md`。

## 作業が分岐してしまった場合

自分が所有する未コミット作業を抱えたまま別PCの変更を取り込むときだけ、**先にブランチとして保存する**。
他担当の作業に以下の手順を自動適用してはならない。

```bash
git checkout -B wip-<PC名>-<日付>
git add -A
git commit -m "WIP: 作業内容"
git push -u origin wip-<PC名>-<日付>
```

そのうえで `main` を取り込み、競合を解消してから `main` へマージする。
いきなり `git pull` や `git checkout .` をしないこと。

## pushできない環境からの受け渡し(クラウド等)

クラウドのLinux検証環境は GitHub へ push できない(git proxy が書き込みを拒否する)。
その環境で作ったコミットは git bundle でWindows PCへ渡し、PCから push する。

```bash
# クラウド側: PCが持っている最新コミットを基点に bundle を作る
git bundle create update.bundle main --not <PC側の最新コミット>
```

```bat
:: PC側: リポジトリ直下に置いた bundle を適用して push
git fetch update.bundle main:refs/heads/cloud-main
git merge --ff-only cloud-main
git branch -D cloud-main
git push origin main
```

リポジトリ直下の `_*.cmd` / `_claude-*.txt` / `*.bundle` はこの受け渡し用の一時ファイルで、
gitignore 済み。コミットに含めない。

## 文字コードと改行

- ソースはUTF-8(BOM無し)。日本語コメント可(MSVCは `/utf-8` 指定済みなので化けない)。
- エディタやツールでCP932へ保存し直さない。BOMを付けない。
- 改行は `.gitattributes` に従う(基本LF、`.ps1` `.cmd` `.bat` のみCRLF)。手動で変換しない。
