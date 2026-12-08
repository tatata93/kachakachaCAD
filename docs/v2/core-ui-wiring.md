# core と UI の結線の台帳

**この表とソースが食い違うと `tests_v2/core_ui_wiring_tests.cpp` が失敗する。**

## なぜこの表があるか

V2 は「幾何は core、画面は薄く」という作りにしてある。
そのため **core に実装があって試験も通っているのに、画面から一度も呼べない** という
状態が起きやすい。実際そうなっていた ── 面に厚みを付ける `BuildPanelSolids`、
任意の曲げ状態を作る `Assembly`、部材の分け方を決める `PanelStrategy` は、
どれも書けていて試験もあるのに、アプリから到達できなかった。

これは読んでも気づけない。**アプリの .cpp から `#include` をたどって届くか** で機械が測る。
名前で数えると、同じ名前の関数が別のヘッダにもあるときに見落とすので、
到達可能性で測る。

## 決まり

- `src/next/kachakacha/**/*.h` と `src/next_occt/**/*.h` のうち、
  `src/apps/cad_next/*.cpp` から `#include` をたどって **届かない** ものは、
  すべてこの表に載っていなければならない。
- 表に載っているのに **届いてしまう** ものがあってもいけない。
  繋いだら表から消す、を強制するためである。
- 「いつ繋ぐか」を必ず書く。書けないものは、そもそも作るべきではなかったということ。

## いま届いていないもの

| ヘッダ | 何ができるもの | いつ繋ぐか |
| --- | --- | --- |
| `base/SourceScan.h` | ソース木の走査 | **繋がない。**試験の道具である |
| `base/TestHarness.h` | 試験の枠組み | **繋がない。**試験の道具である |
| `app/EvaluationQueue.h` | 重い計算を待たせずに回す仕組み | 計算が待たされるようになってから。いまは同期で足りている |
| `document/BrokenReference.h` | 参照切れの見つけ方と直し方 | 開き直しで参照が切れる場面を作ってから |
| `fabrication/OpeningClip.h` | 部材をまたぐ開口の切り出し(3D の領域どうし) | 帯近似の窓は分割軸のパラメータで切る `BandApproximation.h` の `ClipLoopIntoBands` を通した(app/FabricationOpenings)。こちらは V2方式の平らな部材どうしをまたぐ窓を繋ぐとき |
| `fabrication/ManualRole.h` | 役割の手動割り当て | 近似を繋ぐとき |
| `fabrication/PanelEdit.h` | 面の集まりを部材へ組み替える(どの面をどの部材に入れるか) | 面を分類する方式(V2方式)の分け方を人が決められるようにするとき。帯近似(V1方式)の分け方は境目のパラメータで決まるので `fabrication/BandPartition.h` を通した。こちらは面の集合を持つ側で、**決めた分け方を文書へ残す道がまだ無い**(AI_HANDOFF_STATE.md の HUMAN_DECISION) |
| `fabrication/ClosedLoop.h` | 閉じた輪の折り角を解く | 曲げ具合を繋ぐとき |
| `fabrication/FreezeMaterialize.h` | 固めたものを文書のものに変える | 任意状態の固定を繋ぐとき |
| `kernel/OcctPanelSolid.h` | 平らな輪郭に厚みを付けて立体にする | 曲げ状態の固定を繋ぐとき。曲がった面の厚み付けは `OcctThicken.h` が受け持つ |
| `kernel/OcctFabricationTrim.h` | トリム曲面を実外周内の単一区間へ対応させる | **実行時は接続済み。**`FabricationEvaluatorOf` の分離実装 `OcctFabricationSampling.cpp` から呼ぶ。走査は公開 `OcctFaceQuery.h` と同名の `.cpp` しか辿らないため分離実装の呼出を検出できない。UIへ内部ヘッダを直接公開しない |
| `kernel/OcctPlanarExtrudeClosure.h` | 元曲面が終端平面に接する押し出しの内部閉鎖処理 | **実行時は接続済み。**通常の押し出しUI → `BuildExtrudeToFace` の分離実装 `OcctExtrudeToFace.cpp` → この補助へ到達する。公開宣言は `OcctSurfaceExtrude.h` にあり、同名でない分離 `.cpp` を走査が辿れない。実UI109/110と保存再読込・STEPで確認済み。内部のOCCT型をUIへ公開するためのincludeは追加しない |
| `kernel/OcctContactBandContours.h` | 曲面の厚みの開始位置を横切る有限平面上に切断境界を作る | **実行時は接続済み。** 厚みの接触停止から `OcctContactThickness.cpp` と `OcctNearPlanarContact.cpp` を経て呼ぶ。ヘッダはカーネル内で使用する |
| `kernel/OcctFittedContactPaths.h` | 補正した面に対応する厚みの進行経路と接触停止の切断工具を作る | **実行時は接続済み。** 通常の厚み操作から `OcctContactStop.cpp` と `OcctFittedThicknessContact.cpp` を経て呼ぶ。ヘッダはカーネル内で使用する |

### 繋いだもの

- `geometry/CurveJoin.h`(2026-09-13)**消した**。繋いだのではなく、畳んだ。
  同じ仕事をする道が2つあり、画面が通っていたのは `WireConnect` のほうだった。
  `ProcessPolylineCorners` に至っては、名前も同じものが `PolylineCorners.h` にもあり
  (引数だけ違う)、そちらが本物だった。使われていない側を残すと、
  直すときにどちらを直せばよいのか分からなくなる。
- `fabrication/PanelStrategy.h` と `kernel/OcctFaceAdjacency.h`(2026-09-14)。
  展開できない面が1枚でもあると全部を断っていた。断るだけでは、
  切るのか分けるのか形を直すのかが決められない。
  面ごとの曲がり方(`OcctFaceQuery` の標本 → `CurvatureAnalysis`)と、
  面どうしの隣り合わせ(`OcctFaceAdjacency`)を集め、4通りの分け方を作り比べて
  「1枚では作れませんが、3枚に分ければ作れます」まで言う(`app/PanelAdvice`)。
  **分けはしない。言うだけである。** 実際に分けるかどうかは人が決める。
- `fabrication/BandPartition.h`(2026-09-14)。帯の境目を人が決める(§32)。
  「部材を1つにする」「部材を分ける」から使う。見せる前後の姿と、決めたあとに
  書き込む境目を **同じ1つの候補から** 作る。別々に作ると、
  「分けられます」と言った相手と実際に変える境目が食い違う。
  境目はパラメータなので、面の番号を保存せずに文書へ残せる。
- `kernel/OcctFaceQuery.h`(2026-09-14)。立体の面1枚の縁・外向き法線・面積を返す。
  面の押し引き(EX-02)の入口である。取り出した縁を文書のワイヤーにして、
  いままでの押し出しへ渡す。新しい押し出しは作っていないので、
  体積と面数の突き合わせも今までのものがそのまま効く。
- `app/PointSources.h`(2026-09-13)。「中心に点」(`wire.center_points`)と
  「端点と中点に点」(`wire.key_points`)から使う。車輪の中心も窓の中心も、
  それまでは座標を目で読んで手で打ち直すしかなかった。
  測定と最接近からの点は、まだ画面から呼べない(測定の棚へ繋ぐときに足す)。
- `fabrication/ReliefCut.h`(2026-09-13)。利用者が引いた切れ目を、型紙にする前に
  §7.5 の条件で検査するようにした。深すぎる切れ目、開口へ食い込む切れ目、
  交わる切れ目、先端から縁までの残りが足りない切れ目を断る。
  それまでは一度も検査されずに型紙へ載っていて、切ってから分かるほかなかった。
  上限はまだ既定値(深さは部材幅の 55%、残りは 0.5mm)で、画面から変えられない。
- `fabrication/CurvatureAnalysis.h`(2026-09-13)。V2方式で面を展開するとき、
  断るときも通るときも曲がり方を測るようにした。断る文に
  「円筒の面です」「二重に曲がっています。測った点のうち 62% が…」
  「一番曲がっているのは縦 50%、横 50% のあたりです」まで入る。
  ずれの数だけでは、切ればよいのか分ければよいのかが決められなかった。

## 届いてはいるが、まだ使っていないもの

`#include` で届くだけでは「使っている」ことにならない。門はそこまで見ないので、ここに書く。

| ヘッダ | 届き方 | 使っていない中身 | いつ使うか |
| --- | --- | --- | --- |
| `fabrication/Assembly.h` | `FreezeState.h` 経由 | `EvaluateAssembly`(V2方式の折り角つき組立) | V2方式の曲げ状態を持たせるとき。いまは V1方式(BandFold)だけが曲げ状態を持つ |
| `fabrication/FreezeState.h` | 直接 | `FreezeAssemblyState`(V2方式の固定)。使っているのは `FreezeOutput` の列挙だけ | 同上 |

## この門が見ないもの

**カーネル(`src/next_occt`)の引数の型違いは、この門では捕まらない。**
雲側に OCCT が無いので、`KACHACAD_V2_WITH_OCCT` の中は一度も構文検査に通らない。
実際、`FromEdge(edge, tolerance)` と書いて(正しくは `tolerance.modelLinearMm`)、
PC の MSVC で初めて落ちたことがある。

OCCT の宣言だけのスタブを作れば雲でも見られるが、使っているヘッダが78個あり、
本物と食い違えば **第二の真実** になって、かえって当てにならなくなる。
そこで作らない。かわりに **カーネルの変更は小さく刻んで、1往復ずつ PC で確かめる**。

2026-10-13: `kernel/OcctCorrectedThicken.h` は `OcctThicken.cpp` から明示補正時だけ呼ぶ内部実装。
UIの厚みペイン → V2GeometryJob → OcctThicken → CorrectedThickenへ到達する。

2026-12-08: `app/ExtrudeHoleBoundaries.h` は通常押し出しの入力変換
`V2PartCommands::ProfilesOfImpl` から呼び、重複する穴区画と反対向きの共有辺を整理する。
元の曲線定義・参照IDを保持し、包含・予測面数とネイティブ立体検査を共に通す。
`V2WireOcclusion` は常設の「ワイヤー透過」から `V2ViewportDraw` へ接続し、
表示中の面・ソリッドの深度で奥のワイヤー部分を隠す表示専用処理。
保存は既存の図面UI表示設定拡張を使い、形状・選択・吸着と出力は変更しない。
