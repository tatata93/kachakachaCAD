# このPCで最新版を開発する

2026-12-03。自宅用 `codex/home-school-development` に、学校側の
`origin/codex/school/selection-routes` の `bc8c40fda` を通常マージした。
製品ソース・試験・ビルド設定は学校側と同一。並行していた自宅の運用記録は保持した。
元の作業ツリーにある未コミット変更や使用中の配布版は変更していない。

## 開発開始

この文書のあるリポジトリをエディタやCodexのプロジェクトとして開く。
作業フォルダーを確認してから次を実行する。

```powershell
git status --short --branch
git fetch origin
git merge --ff-only origin/codex/home-school-development
```

学校側でさらに開発が進んでいる場合は、作業がない状態で
`git merge origin/codex/school/selection-routes` により取り込む。
他担当の未コミット変更へstash・reset・rebaseを実行しない。
`main` は現在の開発最新版ではない。

## 構成・ビルド

```powershell
.\scripts\doctor.ps1
.\scripts\configure.ps1 -Preset windows-msvc
$env:CMAKE_BUILD_PARALLEL_LEVEL = '2'
.\scripts\build.ps1 -Preset windows-msvc
```

`windows-msvc` はMSVC 2022 x64 / Releaseを使う。
ビルド先はこのリポジトリ内の `build-msvc2022-x64`。
Qt、Open CASCADE、vcpkgは既存の自動検出を使い、PC固有のパスはGitへ追加していない。

## 開発版の起動

```powershell
& .\build-msvc2022-x64\Release\kachakacha_cad_next.exe
```

V2の開発版は `kachakacha_cad_next.exe`。`run-cad.ps1` の既定は旧CADのDebugビルドなので、
上記を使う。通常利用の配布exe・ZIPはこの開発ビルドで置き換えない。

## 検証と共有

```powershell
.\scripts\verify.ps1 -Mode focused
# 完成候補の全体ゲート。使用中のCADによる負荷と重ねない。
.\scripts\verify.ps1 -Mode full
git push origin codex/home-school-development
```

重点検証は初回や共有変更で全体検証へ拡張される。
変更は自分の作業分だけを明示してコミットする。学校側と同じ箇所を同時に実装する場合は担当を調整する。
環境整備の確認と、製品の全回帰・配布認定は区別する。

## このPCでの確認結果

- MSVC 19.44、Qt 6.9.2、Open CASCADE 8.0.1でRelease全ターゲットのビルド成功。
- GUI全回帰・梱包・旧GUI試験を除くCTest 192/192成功、skip 0。
- 通常デスクトップ起動のCTest 1/1成功。環境変数がwindows/offscreenの両条件でWindowsの表示・描画・イベントループを確認。
- 全GUI回帰・配布認定は今回実施していない。既存の非推奨API・未使用引数等のコンパイラ警告は残る。
- 個人用モデル、元ツリーの未コミット変更、使用中の配布exe・ZIPは未変更。
- ローカル証拠: `out/environment-setup/home-latest-20261203/`（ログ、JUnit XML、起動レポート、ハッシュ）。
- 開発exe SHA-256: `3f2daad7d77620ffb5bfe8690115f9b890951fb4f0439d72242138833804bf4c`。
