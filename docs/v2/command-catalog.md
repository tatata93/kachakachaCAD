# Wire-first V2 コマンド台帳

## 1. 目的

この台帳は、利用者が実行するコマンドの安定ID、表示名、入力、出力、受入試験を固定する。
メニュー、ツールバー、右パネル、ショートカット、操作ガイドは同じ `CommandDescriptor` を参照する。
同じ処理へ別IDのコマンドや別controllerを作ってはならない。

各コマンドは次を必ず定義する。

```text
id / labelJa / categoryPath / icon / defaultShortcut / selectionPredicate /
parameterSchema / controllerFactory / operationGuide / acceptanceIds
```

- IDは保存データのFeature typeとは別であり、UI command registry内で安定させる。
- `categoryPath` は固定上位モードではなく、メニューと道具バーの配置分類である。
- 選択不足だけの場合はdisableせずToolSessionを開始し、必要な対象をビューポートから選ばせる。
- 幾何的または文書状態として開始不能な場合だけdisableし、`selectionPredicate` の不成立理由を日本語で表示する。
- Documentを変えるコマンドは必ず `DocumentCommand` を1つ返す。直接変更しない。
- Previewだけの操作、カメラ操作、選択変更はDocumentのUndoへ積まない。
- 作成されるSource Entityはactive groupへ、Derived EntityはFeature用派生groupへ入れる。
- 表中の `AT-X-001から004` は文書上の省略記法である。実装する `acceptanceIds` には範囲内のIDを
  1件ずつ展開して登録する。

## 2. 共通コマンド

| ID | 表示名 | 入力/有効条件 | 結果 | 試験 |
| --- | --- | --- | --- | --- |
| `file.new` | 新規 | 常時。未保存の変更は復元用コピーへ保全 | 空Document | AT-DOC-001 |
| `file.open` | 開く | `.kcd2`、切替後`.kcd` | 読込の検証と未保存変更の保全後にDocument置換 | AT-EXP-001から003 |
| `file.save` | 保存 | 有効Document | 原子的保存 | AT-EXP-004 |
| `file.save_as` | 名前を付けて保存 | 有効Document | 新しいパスへ原子的保存 | AT-EXP-004 |
| `file.settings` | 設定 | なし | 自動保存の設定と復元用KCD2の別ウィンドウでの読込 | AT-EXP-019 |
| `edit.undo` | 元に戻す | Undoあり | 直前transactionを戻す | AT-DOC-005 |
| `edit.redo` | やり直す | Redoあり | 直前Undoを戻す | AT-DOC-005 |
| `edit.delete` | 削除 | 消すものを1つ以上(線・面・作業平面・部品・近似モデル・生成物) | 選んだものを消す(何個でも 1 回の取り消し)。原点の平面と、下流があるものは理由を出して断る | AT-DOC-005 |
| `view.hide_selected` | 選択を隠す | 線・部品・形状ガイドの面を1つ以上 | 画面から隠す。形は消えない | AT-UIX-010 |
| `view.show_all` | すべて表示 | 有効Document | 隠したものを全部出す | AT-UIX-010 |
| `selection.activate` | 選択 | 常時 | 選択toolへ戻る | AT-UIX-001 |
| `sketch.text` | 文字をワイヤーに | 作業面、任意で連続ワイヤー | システムフォントから独立した外周・内周を作る | AT-UIX-001 |
| `sketch.gear` | 平歯車 | 作業面 | 無転位・圧力角20度の外歯平歯車の輪郭と軸穴を作り、任意で押し出しへ進む | AT-UIX-001 |
| `measure.open` | 測定 | 常時 | 非モーダル測定窓 | AT-MEA-001から005 |
| `dimension.open` | 寸法 | D | 駆動寸法と参照寸法の作成・編集 | HP-DIM-01～07 |
| `view.fit_all` | 全体表示 | 可視幾何あり | cameraだけ変更 | AT-UIX-008 |
| `view.align_selection` | 選択に正対 | 作業平面/立体の面/面/線のどれか。複数可 | camera(向き・注視点・倍率)だけ変更。**向きは、向きを持つ相手のうち最初の1つが決める。収まりは選んだもの全部が決める。** 向きの違うものが混じっていたら帯でそう言う | AT-UIX-008 |
| `view.align_selection_back` | 反対側から正対 | 同上 | camera だけ変更(裏側から) | AT-UIX-008 |
| `view.align_horizontal` | 画面の水平線を指定 | 3Dビューまたは左ペインから始点・終点 | camera の画面内回転 | AT-UIX-008 |
| `view.align_workplane` | 正対 | 常時(作業中の作図面) | cameraだけ変更 | AT-UIX-008 |
| `view.display_settings` | 表示設定 | 常時 | 表示属性だけ変更 | AT-UIX-010 |
| `view.number_settings` | 数の設定 | 常時 | 数の棚を前に出すだけ | AT-UIX-010 |
| `view.surface_analysis` | 面の解析 | 常時(選んだ面、無ければ全部の面 + 面を作る・面の編集の下見) | 表示だけ(ゼブラ・曲率・U/V 線・曲率コーム・境目・ずれ、製作性の目安) | AT-SRF-011 |
| `view.analysis_zebra` | ゼブラ | 常時 | 表示だけ(ゼブラの入り切り。棚は開かない) | AT-SRF-011 |
| `view.stage_all` | 設計(すべて出す) | なし | (表示のみ)Ctrl+1 | AT-UIX-010 |
| `view.stage_no_grid` | グリッドを消す | なし | (表示のみ) | AT-UIX-010 |
| `view.stage_no_construction` | 完成形(補助線も消す) | なし | (表示のみ)Ctrl+2 | AT-UIX-010 |
| `view.stage_selection_only` | 選択だけ | なし | (表示のみ)Ctrl+3 | AT-UIX-010 |
| `entity.rename` | 名前を変える | エンティティ、新しい名前 | RenameEntity | AT-DOC-005 |
| `snap.toggle` | スナップ | 常時 | 通常snap ON/OFF | AT-UIX-004 |
| `group.set_active` | 作業中グループ | group 0または1 | active group更新 | AT-UIX-006 |
| `workplane.set_active` | 作業平面を使用 | WorkPlane 1つ | active work plane更新 | AT-WPL-003 |

`file.new/open` の確認dialogで破棄を選ばない限り、現在Documentを変更してはならない。

## 3. 作図コマンド

| ID | 表示名 | 入力/主要パラメータ | 出力 | 試験 |
| --- | --- | --- | --- | --- |
| `draw.point` | 作図点 | Shift+D、3D位置または平面UV | Point | AT-WIR-001, AT-MEA-005 |
| `draw.line` | 直線 | 始点、終点/長さ/方向 | Wire(Line) | AT-WIR-001, AT-UIX-003 |
| `draw.polyline` | ポリライン | 2点以上、Backspace対応 | 1 Wire(複数Line) | AT-WIR-002 |
| `draw.rectangle` | 矩形 | 2隅または幅/高さ | closed Wire | AT-EXT-001 |
| `draw.circle` | 円 | 中心、半径 | closed Wire(Circle) | AT-WIR-001 |
| `draw.arc` | 円弧 | 方式+方式別入力 | Wire(Arc) | AT-WIR-007 |
| `draw.bezier` | ベジェ | 4制御点 | Wire(Bezier) | AT-WIR-001 |
| `draw.spline` | スプライン | 通過点2以上、degree | Wire(B-spline) | AT-WIR-001 |
| `wire.trim` | トリム | 何も選ばず道具を持ち線上をホバー→消える区間(画面の全線との最近交点間、無ければ線ごと)がプレビューされ、押すと確定。先に2本選ぶ旧手順(対象線+境界+残す側)も可 | TransformWire(区間を除いた残り。円は円弧化、真ん中なら2本の open wire) | AT-WIR-006 |
| `wire.extend` | 延長 | 何も選ばず道具を持ち端点近くをホバー→伸びる先(画面の全線のうち最近傍)がプレビューされ、押すと確定。先に2本選ぶ旧手順(対象端+境界)も可 | TransformWire | AT-WIR-006 |
| `wire.split` | 分割 | 何も選ばず道具を持ち線上をホバー→最近傍交点に×がプレビューされ、押すと確定。先に2本以上選ぶ旧手順(segment、parameter/交点)も可 | TransformWire(2本のwireに分割) | AT-WIR-001,006 |
| `wire.move` | 移動 | 作図点・ワイヤー・部品、2点 | 作図点の座標更新、ワイヤー・部品の変換 | AT-WIR-006 |
| `wire.copy` | コピー | 作図点・ワイヤー・部品、2点 | 元を保持し位置を変えて複製 | AT-WIR-006 |
| `wire.mirror` | ミラー複製 | 作図点・ワイヤー・部品、鏡の線2点 | 元を保持し鏡映した複製を作成 | AT-WIR-006 |
| `wire.rotate` | 回転 | 作図点・ワイヤー・部品、中心と向き2点 | 作図点の座標更新、ワイヤー・部品の変換 | AT-WIR-006 |
| `wire.scale` | スケール | 作図点・ワイヤー、中心と倍率か、中心・基準・行き先の3点 | 作図点の座標更新、ワイヤーの変換。倍率が 0 以下・1 は UI-X005 | AT-WIR-006 |
| `wire.join` | 結合 | 線 2 本以上(何本でも。端でつながっていること) | TransformWire(1 本の並び。端が離れていれば断る) | AT-WIR-004,006 |
| `wire.coincident` | 端点一致 | 2端点、動かす側 | TransformWire | AT-WIR-006 |
| `wire.tangent` | 接線接続 | 2 segment端、動かす側 | TransformWire | AT-WIR-006 |
| `wire.curvature` | 曲率接続 | 2曲線端、動かす側 | TransformWire | AT-WIR-006 |
| `wire.chamfer` | C面取り | 連続選択した複数辺（一括は残す側自動・B=0）。2辺では選択順に A・B、A の切戻し(数の棚の面取り量)、面取りの棚の B の切戻し(0 なら対称)・A/B の残す側 | TransformWire(secondScalarMm / firstKeepSide / secondKeepSide) | AT-WIR-006 |
| `wire.fillet` | R丸め | 連続選択した複数辺、半径（一括は残す側自動）。2辺では A/B の残す側も指定可 | TransformWire | AT-WIR-006 |
| `wire.offset` | オフセット | ワイヤー1以上、距離、加工平面（自動／現在の作図面／登録済み平面）、3D下見→Enter | TransformWire(Offset)を線ごとに 1 つ(まとめて 1 回で戻る)。元は残す | AT-WIR-006 |
| `wire.meet_lines` | 2線を交点まで | 直線2本 | TransformWire(MeetLines) | AT-WIR-006 |
| `wire.intersection_points` | 交点に点 | ワイヤー2以上 | 交点ごとに CreatePoint。線は変えない | AT-MEA-005 |
| `help.copy_diagnostics` | 診断情報をコピー | いつでも | いまの状態を短い文にして貼り板へ。文書は変えない | AT-UIX-011 |
| `wire.center_points` | 中心に点 | ワイヤーまたは曲線上の位置1以上 | 円・円弧の中心、または選んだ位置で曲線に接する曲率円の中心に CreatePoint。元線を保持 | AT-MEA-005 |
| `wire.key_points` | 端点と中点に点 | ワイヤー1以上 | 始点・終点・中点に CreatePoint。線は変えない | AT-MEA-005 |
| `wire.spaced_points` | 曲線に等間隔の点 | 辺を複数選択、間隔mm／等分数、端点有無、向き反転、下見→確定 | 各辺の弧長に沿う座標固定のCreatePointをまとめて1回のUndo。最大1,000点。元線への依存なし。辺をまたがず、閉曲線の重複終点は作らない | AT-MEA-005 |
| `wire.corner_chamfer` | 角の加工(落とす) | ワイヤー1以上、面取り量、面取りの棚の「この頂点の角だけ」+ 頂点番号 | TransformWire(CornerChamfer、cornerIndex)を線ごとに 1 つ(まとめて 1 回で戻る)。直線どうしの角を全部、または 1 つ | AT-WIR-006 |
| `wire.corner_fillet` | 角の加工(丸める) | ワイヤー1以上、丸め半径、同上 | TransformWire(CornerFillet、cornerIndex)を線ごとに 1 つ(まとめて 1 回で戻る) | AT-WIR-006 |
| `wire.array_linear` | 直線に並べる | ワイヤー1つ以上、個数(2〜200)、間隔または端から端まで | 個数-1 だけ TransformWire(Copy)。元は残す。まとめて1回で戻せる。UI-A001〜A003 | AT-WIR-006 |
| `wire.array_circular` | 円に並べる | ワイヤー1つ以上、個数(2〜200)、全体の角度、中心。軸は作図面の法線 | 個数-1 だけ TransformWire(Rotate)。360度なら最後を元に重ねない。UI-A001/A002/A004/A005 | AT-WIR-006 |
| `wire.set_datum` | 基準線に設定 | ワイヤー1以上 | SetDatum(true) | AT-DOC-005 |
| `edit.numeric` | 数値で編集 | 作業平面か線を1つ | 編集の棚を出す。「変更を適用」で UpdateFeatureDefinition(平面は PointNormal に、線は種類を保って点/中心/半径/角度を差し替え)。原点面は UI-E002、種類が混ざった線は UI-E003 | AT-WIR-001, AT-UIX-001 |
| `wire.clear_datum` | 基準解除 | ワイヤー1以上 | SetDatum(false) | AT-DOC-005 |
| `workplane.create` | 作業平面を作る | 方式+方式別Entity | WorkPlane | AT-WPL-001,002 |
| `fabrication.merge_parts` | 部材を1つにする | 製作モデル1つ + 棚の「曲げる部材」の番号1つ | **1度目は前と後を見せるだけ(文書を変えない)。2度目で分け方を変える。** Esc か道具替えでやめる | AT-FAB-005 |
| `fabrication.split_part` | 部材を分ける | 同上 | 同上 | AT-FAB-005 |
| `fabrication.set_unfold_base` | 展開の基準にする辺 | 製作モデル1つ + 棚の「曲げる部材」の番号 | Fabrication Feature 更新(`unfoldBaseRail`)。展開しても動かさない辺を決める | AT-FAB-011 |
| `group.create` | グループを作る | 任意 | Groupを作りEntityのgroupIdを移す | AT-UIX-006 |
| `group.dissolve` | グループを解く | グループの行 | Groupを消し中身は親へ | AT-UIX-006 |
| `group.rename` | グループの名前を変える | グループの行 | Group displayName | AT-UIX-006 |
| `grid.edit` | グリッド | 間隔、副点、原点、角度（数値・3Dビューまたは左ペインから2点） | 表示とスナップの設定 | AT-UIX-005 |
| `grid.move_origin` | グリッド原点を移動 | 原点handle、snap先 | Document settings | AT-UIX-005 |

`draw.arc` の方式は `3点 / 両端と半径 / 始点と接線 / 始点と法線`。別コマンドIDへ分裂させず、
parameter schemaのdiscriminatorにする。

## 4. 部品コマンド

| ID | 表示名 | 入力/主要パラメータ | 出力 | 試験 |
| --- | --- | --- | --- | --- |
| `surface.gpt_create` | 曲線から近似面 | 独立した面生成。外周と内部線を既定で自動判別し、候補切替・番号/色/方向矢印・線クリックで手動修正。閉じた外周＋任意の内部線（近似）、または2つ以上の断面。入力一覧・順番・反転・標本偏差の最大/RMS付きプレビュー・確定・取消 | GuideSurface | AT-GPT-S001, AT-GPT-S002 |
| `surface.from_lines` | 面にする | ツール先行→線を追加・解除→Enter。選択先行も可。離れた区間を含むWireは24区間まで実接続で検出（曲面は近似、G0、未使用区間を明示。面の実形状を下見表示し、計算中/生成不可を表示。複数候補の作成対象・方式・張り方を選択。元の面の曲率を使う候補では選択した閉じた穴輪郭だけを既定で使う。既存の穴を保持した切り出しも選べる。滑らかなドーム（近似）は断面の丸みを広げる。G0境界のみ、内部ガイド/G1/G2は明示拒否。不要な区画は作るを外す）。選んだ線(端点のつながりから閉じた輪を全部見つける。平面 / 4 辺で平らでない → 四辺面 / それ以外 → 境界面 / 輪が無ければロフト)。T 字で線を分ける。端が離れていれば 寄せるか そのまま。輪ごとに作り方を変えられる。元の線は残す。近道 Shift+F | GuideSurface(輪ごとに 1 枚) | AT-GEO-001, AT-GEO-002, AT-GEO-008 |
| `surface.create` | 面を作る | 選んだ線・面、作り方(推奨あり)、役割スロット、断面順 | GuideSurface | AT-GEO-001から006, AT-GEO-008, AT-UIX-007 |
| `surface.match` | 面を合わせる | 道具から始める。直す面の縁 → 合わせ先の縁、G0/G1/G2。3Dビューで縁の近くを押すか、左一覧の右クリック「部分を指定」→「縁」から選ぶ | GuideSurface(新しい面。元の面は残す) | AT-SRF-005 |
| `surface.bridge` | 面をつなぐ | 道具から始める。縁 A → 縁 B、両端の G0/G1/G2、張りの強さ。縁は「面を合わせる」と同じ入口から指定する | GuideSurface | AT-SRF-006 |
| `surface.refit` | 面を整える | 道具から始める。面 1〜任意、許容(mm)。1 枚ずつ作り直す | GuideSurface(面ごと) | AT-SRF-007 |
| `surface.mirror` | 対称に写す | 道具から始める。面 1〜任意、対称面(車体の中心 / X=0 / Z=0 / 作業平面)。近道 Shift+M(M は測定) | GuideSurface(面ごと) | AT-SRF-008 |
| `surface.iso_curves` | U/V 線を取り出す | 道具から始める。面 1〜任意、向き(U/V/両方)と本数 | Wire | AT-SRF-009 |
| `guide.revolve` | 回転体 | 断面の線 1 本以上 + 軸の直線 1(最後に選ぶ)、回転体の角度(度) | GuideSurface を断面 1 本ごとに 1 枚(作り方 Revolve: 核が断面を軸のまわりに回した面を作る。写しのロフトではない。まとめて 1 回で戻る)。REV-E001〜E003、GEO-G009 | AT-GEO-003 |
| `guide.set_method` | 面の作り方 | 常時。使わない役割の行が残っていれば断る | 表の method | AT-GEO-008 |
| `guide.add_row` | 選択を表へ | ワイヤーか形状ガイドの面1以上。役割は作り方で使うものから選ぶ | 表の行 | AT-GEO-008, AT-UIX-007 |
| `guide.append_row` | 選択を既存行へ追加 | 表の行1、ワイヤー1以上 | 表の行 | AT-GEO-008, AT-UIX-007 |
| `guide.row_up` | 行を上へ | 表の行1 | 表の並び | AT-GEO-008, AT-UIX-007 |
| `guide.row_down` | 行を下へ | 表の行1 | 表の並び | AT-GEO-008, AT-UIX-007 |
| `guide.row_remove` | 行を削除 | 表の行1 | 表の行 | AT-GEO-008, AT-UIX-007 |
| `guide.row_reverse` | 向きを反転 | 表の行1 | 表の行 | AT-GEO-008, AT-UIX-007 |
| `guide.build` | 表から面を作る | 表の行1以上。離した面は右の距離欄を使う | GuideSurface | AT-GEO-008 |
| `guide.clear` | 表を空にする | 表の行1以上 | 表 | AT-GEO-008 |
| `wire.project` | 面へ投影 | WireChain、対象、方向、hit policy | derived Wire | AT-FAB-007 |
| `wire.wrap_project` | 回り込み投影 | 未選択から開始可能。ワイヤーと可展面1枚、配置基準点 | 等長巻き付けで開始する投影ツール。複数面は方向／最近点へ切替。滑らかな編集可能ワイヤーを既定に1Undoで生成。読み取り専用ProjectWireも明示選択可能、元の線は保持 | AT-FAB-006, PROJ |
| `wire.project_surface` | 面へ投影 | 未選択から開始可能。ワイヤーと形状ガイド／ソリッドの選択フェイス／作業面 | 方向／巻付け／最近点の3方式。方向は入力別指定、複数面対応。選択面だけの3Dプレビューを確認しEnter。既定は独立した編集可能ワイヤーで、読み取り専用も選べる。Escはツール・設定を維持 | AT-FAB-013, AT-SRF-010, PROJ |
| `part.extrude` | 押し出し | 道具→閉輪郭/形状ガイド面。方向の直線、反転、距離/両側、面/線の斜面/端点/点の終端（[仕様](ui-redesign/EXTRUDE_EXTENSIONS.md)） | Part/GuideSurface/Wire/Part+Wire | AT-EXT-001から008, AT-UIX-013 |
| `part.curved_emboss` | 曲面押し出し（近似） | 支持面1面→閉輪郭→高さ・抜き勾配/斜めの独立ボタン→下見→Enter | 固定Part/Wire/Part+Wire | AT-EXT-001 |
| `part.fillet` | フィレット(立体の辺) | 部品 1、辺 1以上、半径。辺は3Dビューか左一覧の右クリック「部分を指定」→「辺」から指定する。選んだ辺をもう一度指定すると外れる | 丸めた Part(EdgeFinish。辺は真ん中の点で持ち、開き直したら同じ辺を丸め直す。元の部品は隠す)。大きすぎれば KER-R001、辺が無ければ KER-R002 | AT-FIN-001 |
| `part.chamfer` | 面取り(立体の辺) | 部品 1、辺 1以上、距離(両側に同じ)。辺の指定はフィレットと同じ | 落とした Part(EdgeFinish)。同上 | AT-FIN-001 |
| `part.shell` | 中空化(面を開けて厚みを残す) | 道具から始める。部品 1(3Dで開けたい面を押す)、抜く面 1以上(何枚でも。押し直すと外れる)、肉厚 | 内側へ肉厚を残した Part(ShellSplit method=0。面は面の上の点で持ち、開き直したら同じ面を抜き直す。元の部品は隠す)。作れなければ KER-H001、面が無ければ KER-H002 | AT-FIN-002 |
| `part.split` | 分割(立体を平面で2つに) | 道具から始める。部品 1、平面 = いまの作業平面(棚の「ずらす」で法線の向きへ動かす) | 両側 2 つの Part(ShellSplit method=1、side=+1/-1。平面の点と法線を持つ。元の部品は隠す)。平面が部品を通らなければ KER-H005 | AT-FIN-003 |
| `part.revolve` | 回転体(立体) | 道具から始める(0個から押せる)。閉じた輪郭 1以上(外周と穴)+ 回転軸の直線 1、作り方(全回転/角度指定/対称回転)、操作(新しい部品/足す/引く。足す・引くは相手の Part 1) | Part(CreateSolid。体積は Pappus の予測と突き合わせ、合わなければ KER-O002 で断る)。1 回で戻る | AT-SOL-001 |
| `part.loft_solid` | ロフト立体 | 道具から始める。閉じた断面 2以上(何個でも。押した順に通す)、操作(新しい部品/足す/引く) | Part(CreateSolid)。ガイド付き・中心線付きは押せない形で理由を出す | AT-SOL-002 |
| `part.sweep` | スイープ | 道具から始める。閉じた輪郭 1以上 + 経路の線 1以上(1 本につながる並び。輪郭の平面から始まる)、操作(新しい部品/足す/引く) | Part(CreateSolid。姿勢は経路に追従)。ねじれ指定・ガイド付きは押せない形で理由を出す | AT-SOL-003 |
| `part.thicken` | 面に厚みを付ける | 道具から始める(0個から押せる)。3Dで形状ガイドの面を選ぶ(何枚でも)、法線に沿う厚みまたは指定方向の移動距離、作り方(外側/中央/内側/面まで)。指定方向は独立保存。接触停止は指定距離以内の最初の接触を使う | Part を面ごとに 1 つ(まとめて 1 回で戻る) | AT-EXT-001 |
| `part.surface_jig` | 治具を作る | 形状ガイドの面1つ以上(何枚でも)、治具のすき間、治具の厚み(符号で表側/裏側) | 面ごとに当たり面(OffsetGuide、すき間 0 なら作らない)+ 当て板(ThickenSurface)を 1 組、全部をひとまとまりで。JIG-E001〜E003 | AT-EXT-001 |
| `part.thickness_placement` | 厚みの付け方 | 常時。外側→中央→内側の順に切り替える | 次の厚み付けの付け方 | AT-EXT-001 |
| `part.thicken_to_plane` | 面を平面まで立体に | 未選択から厚みの右ペインを構える。形状ガイド 1 以上(何枚でも)と作業平面 1。面が平面をまたげば断る | ソリッドのみ/境界ワイヤーのみ/両方を選択し、下見をEnterで確定(まとめて 1 回で戻る) | AT-EXT-001、HP-TH-OUTPUT |
| `part.from_wire_cage` | ワイヤー群から部品 | scope、patch候補、採用候補 | 1以上のPart(閉シェルごとに 1 つ。各部品はそのシェルの線だけを記録。まとめて 1 回で戻る) | AT-GEO-010から013 |
| `part.overlap_inspect` | めり込み一覧 | KCDの全ソリッド（非表示を含めるか選択） | 通常3Dビューで領域→残す/削る→側→Enter。右ペインで設定。検査だけでは変更しない | HP-CT-02 |
| `part.contact_wire` | 交わりにワイヤー | 部品A/B各1、生成境界を選択 | 独立Wire、元の両部品保持 | HP-CT-01,03 |
| `part.trim_overlap` | めり込みを削る | 部品A/B各1、領域ごとに削る側を指定 | 各連結Part、任意で境界Wire | HP-CT-02 |
| `part.split_overlap` | 交わりで分割 | 部品A/B各1、残す領域を指定 | 各連結Part、相手保持、任意で境界Wire | HP-CT-04 |
| `part.boolean_add` | 足す | target Part 1、tool Part 1以上(何個でも。順に足す) | Part | AT-EXT-007 |
| `part.boolean_cut` | 引く | target Part 1、tool Part 1以上(何個でも。順に引く) | 1以上のPart | AT-EXT-007 |
| `part.boolean_intersect` | 交差 | target Part 1、tool Part 1以上(何個でも。全部に共通する部分) | Part(重ならなければ KER-B004、土台のままなら KER-B003 で断る) | AT-EXT-007 |
| `part.move` | 部品の移動 | Part 1以上(何個でも)、2点(始点→終点) | 変換した Part(TransformPart、元は隠す)。1 回で戻る | AT-EXT-001 |
| `part.copy` | 部品のコピー | Part 1以上、2点 | 写した Part(元は残す) | AT-EXT-001 |
| `part.mirror` | 部品のミラー | Part 1以上、2点(鏡の線。面は作業平面に垂直) | 鏡に写した Part(元は残す。体積が変わったら KER-P003 で断る) | AT-EXT-001 |
| `part.rotate` | 部品の回転 | Part 1以上、3点(中心・始まり・終わり。軸は作業平面の法線) | 回した Part(元は隠す) | AT-EXT-001 |
| `part.array_linear` | 部品を直線に並べる | Part 1以上、個数・間隔・向き(配列の棚) | 写した Part(元を含めて個数)。1 回で戻る | AT-EXT-001 |
| `part.array_circular` | 部品を円に並べる | Part 1以上、個数・中心・全体の角度(配列の棚) | 写した Part(元を含めて個数)。1 回で戻る | AT-EXT-001 |
| `derived.freeze` | 現在状態を固定 | Derived Wire/Part 1以上 | Frozen Wire/Part | AT-DOC-004, AT-FAB-014 |

押し出し内の `足す/引く` と単独Booleanは同じ `BooleanFeature` 評価器を使う。UI入口が違っても
演算実装を複製しない。

## 5. 製作コマンド

| ID | 表示名 | 入力/主要パラメータ | 出力 | 試験 |
| --- | --- | --- | --- | --- |
| `fabrication.create` | 製作モデルを作る | Part か GuideSurface 1 以上(何個でも 1 つのモデルへ)、strategy、settings | FabricationModel | AT-FAB-001から005 |
| `fabrication.assign_role` | 境界の役割 | WireChain、role | Fabrication Feature更新 | AT-FAB-006 |
| `fabrication.assign_relief_cut` | 切れ目にする | 開いたワイヤー1以上 | Fabrication Feature更新(reliefCutWires)。平らな部材の型紙に切れ目(RELIEF 層)。閉じた線は FAB-M005、部材に載っていなければ FAB-M003 | AT-FAB-006 |
| `fabrication.preview_update` | プレビュー更新 | 編集中設定 | Document外preview | AT-PER-001,002 |
| `fabrication.create_pattern` | 型紙を作る | panel選択、用紙設定 | Pattern | AT-FAB-001,002,007 |
| `fabrication.set_assembly` | 組立状態 | master%、個別Fold | Fabrication Feature更新 | AT-FAB-009から011 |
| `fabrication.set_method` | 近似の方式を切り替える | なし | (設定のみ) | AT-FAB-015 |
| `fabrication.freeze_output` | 固定で作るもの | なし | (設定のみ) | AT-FAB-011 |
| `fabrication.set_connection_scope` | 接続スコープ | ワイヤー | Fabrication Feature更新 + CreateWire | AT-FAB-015 |
| `fabrication.freeze_state` | 現在状態を固定 | panel、対象部材、生成内容・生成先、板厚位置 | 短辺を含むWire/近似面/Part。同一文書または別kcd2 | AT-FAB-011,012,014 |
| `fabrication.freeze_flat` | 展開状態(0%)を線にする | 製作モデル1以上 | Wire(0% の輪郭)。曲げ具合は変えない | AT-FAB-011 |
| `fabrication.freeze_target` | 目標形状(100%)を固定 | 製作モデル1以上 | Wire/Part/両方(100% の目標形状)。曲げ具合は変えない | AT-FAB-011 |
| `fabrication.freeze_wires` | 輪郭を線にする | 製作モデル1以上 | Wire(いまの曲げ状態の輪郭)。固定で作るものの設定に関わらず線のみ | AT-FAB-011 |
| `fabrication.edit_part` | 近似部品の編集 | 製作モデル1 | (棚を出すだけ。文書は変えない) | AT-FAB-005 |

`fabrication.preview_update` だけはDocumentへcommitしない。`create` または設定更新の確定時に、
previewで使った同じDefinitionを再検証してcommitする。

## 6. 出力コマンド

| ID | 表示名 | 入力/有効条件 | 結果 | 試験 |
| --- | --- | --- | --- | --- |
| `export.validate` | 出力を検査 | 明示対象1以上 | ExportReport | AT-EXP-011 |
| `export.stl` | STLで保存 | valid Part 1以上 | `.stl` | AT-EXP-010,011 |
| `export.step` | STEPで保存 | valid Part 1以上 | `.step` | AT-EXP-010,011 |
| `export.svg` | SVGで保存 | Wire/Pattern 1以上 | `.svg` | AT-EXP-012 |
| `export.dxf` | DXFで保存 | Wire/Pattern 1以上 | `.dxf` | AT-EXP-012 |
| `export.pdf_1to1` | 1:1 PDFで保存 | Pattern 1つ | `.pdf` | AT-EXP-013 |

各保存コマンドは内部で `export.validate` と同じserviceを再実行する。画面の事前検査だけを信用しない。

## 7. ビュー操作ID

次はDocument commandではないが、入力割当を一意にするためregistryへ置く。

```text
view.orbit
view.pan
view.zoom
view.cube_drag
view.cube_face
view.rotate_world_x/y/z
view.rotate_local_x/y/z
```

`view.cube_drag` とXYZ回転は共通 `ViewController` のquaternion更新を使う。モデル変換コマンドを呼ばない。

## 8. 完全性ゲート

`UIX-011`: 通常UIの全コマンド入口はこの台帳の一意なID、controller、service、受入試験へ結び付ける。

WP-08は `AT-UIX-011` としてregistryの全IDについて次を自動検査する。

1. ID重複なし。
2. 日本語label、icon、selection predicate、operation guide、acceptance IDが空でない。
3. Document変更コマンドにcontrollerとCommand builderがある。
4. メニューとtoolbarが別controllerへ接続されていない。
5. 通常UIに登録された未台帳IDがない。
6. 台帳の必須IDがアプリregistryに全てある。
7. 無効状態の理由が空でない。
8. UIだけ存在しserviceを呼ばないcontrollerがない。

### 近似の分割間隔（既存命令の設定）
`fabrication.create` の帯近似に「間隔を自動調整」を追加。偏差の大きい区間から細分化し、最小幅と部材数上限を守る。新命令や別リボン項目は増やさない。従来版の枚数指定は不等間隔への配分に使う。

既存の生成命令は対象部材欄が空なら全体、番号指定なら該当部材のみを扱う。生成先は同一文書／別kcd2。
近似の確定時にもワイヤー／ワイヤー＋近似面の自動生成を選択できる（既定は近似モデルのみ）。
詳細: [FABRICATION_GENERATION.md](ui-redesign/FABRICATION_GENERATION.md)。新しい命令IDは追加しない。

| `export.selection` | 選択を出力・配置 | 3D／左一覧で選択、形式と配置 | 3DプレビューからSTL/STEP/KCD | AT-EXP-015 |
| `export.kcd` | 別KCDへ出力 | 任意の選択形状、配置基準 | 現在形状の独立KCD | AT-EXP-016 |
| `output.copy` | 同一KCDへ出力 | 任意の選択形状、配置基準 | 現在形状の独立コピー | AT-EXP-016 |

| Command | 表示 | 入力 | 出力 | 試験 |
| --- | --- | --- | --- | --- |
| `workplane.from_face` | 面で作図 | 形状ガイドの面・ソリッドの表面を選択、または起動後にクリック | 同一平面を再利用しグリッド・スナップで作図。曲面では選択位置の接平面 | AT-WPL-001 |
| `fabrication.from_face` | フェイスを近似 | ソリッドのフェイス | 独立した面を取り出して従来近似を開始 | AT-FAB-011 |

フェイス抽出は元ソリッドに追従しない独立コピー。近似を取消した場合も抽出面は残り、Undoで取り消せる。

## 画像

| ID | 道具 | 操作 |
| --- | --- | --- |
| `image.place` | 画像を貼る / 編集 | 作図→基本作図→画像。画像と貼付先を指定。画像を左ドラッグして追従表示、離して仮置き、Enterで確定。基準点と画像/CADの2点を全て主3Dビューで指定可能。左右反転・透明度を編集可能。画像を選んで同じ道具で再編集。PNG/JPEG/BMPをPNGとしてKCD内包。投影／面に沿わせるを選択。 |

## 道具検索と表示範囲

| ID | 道具 | 操作 |
| --- | --- | --- |
| `tools.search` | 道具を検索 | Ctrl+Kで右ペインから全モードの道具を検索。名前・カテゴリ・説明・IDに一致する道具を表示し、選択を保って開始。 |
| `view.fit_selection` | 選択にズーム | 選択したワイヤ・点・面・立体・画像の範囲を表示。 |
| `view.isolate` | 選択を局所表示 | 選択した対象だけを表示。選択解除後も維持。以後作った対象は表示。 |
| `view.restore_isolation` | 局所表示を解除 | 文書の表示設定を変更せず、局所表示前の範囲に戻す。 |

### 2026-10-05 入力順の修正
`measure.open` は起動後に線・測定点を拾える。直線・2点の作業面U/V成分も表示する。
`edit.numeric` は作図ツールから切り替えて後から対象を選べる。
`draw.arc` の両端半径・始点接線に反転ボタン、`image.place` に回転有無付き4点フィットを追加。
詳細とV1/Jw_cadとの差は [操作点検](ui-redesign/INTERACTION_AUDIT_2026-10-05.md)。

## 組み立て説明書（2026-10-10改訂）

| ID | 操作 | 対象・結果 |
| --- | --- | --- |
| `instructions.scene_editor` | 画像エディター | 場面を選び、3D部品・視点・矢印・文章を編集 |
| `instructions.sheet_editor` | 用紙編集 | 用紙を選び、3D場面の参照・PNG/JPEG・文字を配置 |
| `instructions.paper` | 用紙サイズ | A4/A3/A5/Letter/自由サイズ、幅・高さmm、縦横を設定 |
| `instructions.place_scene` | 場面を配置 | 右ペインで場面を選び用紙をクリック。UUIDで元場面を参照し、編集を反映。ダブルクリックで場面編集へ戻る |
| `instructions.insert_image` | 画像を貼る | PNG/JPEGを選んで用紙へクリック配置。元画像をkciへ内包 |
| `instructions.new_page` | 場面・用紙を追加 | 現在のエディターへ独立した場面または用紙を追加 |
| `instructions.duplicate` | 場面・用紙を複製 | 現在の場面または用紙を複製。用紙内の場面参照は維持 |
| `instructions.capture` | 現在のモデルを選ぶ | 表示中の部品・面から使うものを選択し、画像エディターの3D場面へ配置 |
| `instructions.model_file` | 別のモデルを読込 | 別KCDの表示中の部品・面を選び、3D場面へ追加 |
| `instructions.move` | 選択・移動 | 場面では3D配置を移動。用紙では図・画像・文字をドラッグ移動、右下ハンドルでサイズ変更、位置・寸法mmでも調整 |
| `instructions.arrow` | 矢印 | 画像エディターで始点から先端へドラッグ、または2クリック。選択・移動で始点の丸・先端の四角を調整 |
| `instructions.text` | 番号・文章 | 場面・用紙をクリックして文字配置。フォント、文字サイズpt、太字・斜体、選択文字の更新 |
| `instructions.remove` | 図から除去 | 選択物を場面または用紙から除去。元CADは変更しない |
| `instructions.save` | 説明書を保存 | 場面の3D表示形状・視点と用紙の配置を .kci version 3へ保存 |
| `instructions.open` | 説明書を開く | version 1/2/3を読み込み。旧版は場面を参照する用紙へ移行 |
| `instructions.image` | 場面・用紙を画像出力 | 現在の場面または用紙を指定解像度・Qt対応画像形式で出力。選択強調は含めない |
| `instructions.pdf` | 説明書PDF | 全用紙を各用紙の寸法・縦横でPDF出力 |

用紙の場面図は保存PNGへ置換せず、場面のUUID参照から3D表示形状を再描画する。
参照先の場面を編集すると同じ場面を使った全用紙へ反映する。元CADとの自動追従は行わない。
説明書はCAD正本と別の表示形状スナップショットであり、輪郭・隠線は表示メッシュによる近似。
画像エディターと用紙編集の新機能は全検証ゲート前（2026-10-10時点）。対応範囲・検証は
[説明書仕様](ui-redesign/ASSEMBLY_INSTRUCTIONS.md)を参照。

### part.curved_emboss — 曲面押し出し
部品→作成→曲面押し出し。支持面（形状ガイドまたはソリッドのフェイス）とその上の閉じたワイヤーを選ぶ。
高さ、抜き勾配/斜め押し出しの独立ボタン、角度・方位、許容偏差、生成物を指定→プレビュー→Enter。
ワイヤーのみでは元の立体を変更しない。面＋ワイヤーは閉じた立体と独立した境界ワイヤー。
確定形状は独立コピーとして保存。角度指定時の輪郭は近似で、標本で測った偏差を表示する。
複数面をまたぐ輪郭、穴・複数輪は一度に扱わず拒否する。自交差・開いた輪・面外の線も確定しない。

作図の共通入力設定: 上部「作図面」横の「平面内／3D作図」。独立した実行命令ではなく新規作図の入力範囲を指定する。初期値は平面内。面外数値は拒否し、編集・測定・平面参照点の選択には適用しない。

### 2026-10-09 既存の面・押し出し入力の補強
新規命令は追加しない。平面輪郭のT/X接続は実3D交点で区画を検出。区画の内側クリックは隣接区画から独立。面のおまかせは、役割分類が成立しない閉じた空間線網を全入力が使える場合のみ区画別生成へ切り替える（曲面は近似、24辺上限）。

### dimension.open — 寸法
作図→注記→寸法、または選択状態の3DビューでD。自動判定では対象を選択→空白に配置→数値→Enter。数値をダブルクリックして再編集。右欄で種類を手動指定する操作も維持。作図線の長さ・水平/垂直・半径/直径・2直線角度・2端点間距離。連続作成、既存寸法の文字/一覧から編集、Undo/Redo、kcd2保存に対応。詳細と対応範囲はui-redesign/DIMENSION_TOOL.md。

2026-10-11: 製作のGPT近似の新規入口を廃止（既存method=2の読込・生成は保持）。面作製のGPT版は継続する。近似の通常欄は枚数・許容誤差・方向・自動間隔、方式と候補比較は折り畳む。元曲面を直接評価し、生成帯は下見と同じレール対応を保持する。ADR 0030、HP-AP-QUICK / HP-AP-OUTLINE-115。

2026-10-17: 同一命令のRibbon入口3個を統合し、未実装の予約6入口を通常一覧から外す。方式ID・保存形式は維持。作業平面の支持面入力未接続3方式は理由付き選択不可とし、直線上でも直角面を作れるよう修正。全コマンドの個別図付き手順は `docs/manual/tools/`、入力方式別例は `docs/manual/tool_variants.py`。
