# Wire-first V2 実装パッケージ

## 1. この計画の使い方

実装は下表の単位で行う。担当AIは1回に1パッケージだけを所有する。状態の正本はこの表である。

| ID | 状態 | 依存 | 担当領域 |
| --- | --- | --- | --- |
| WP-00 | 完了(`25d9982`、文書監査、Windows 18試験、self-test) | なし | 規範文書と受入基準の凍結 |
| WP-01 | 完了(`codex/v2-wp01-build-scaffold`、v2試験4本、Windows全試験) | WP-00 | V2 build scaffold、依存、ライセンス |
| WP-02 | 完了(Codex、2026-11-04段階12。形状転送KER-X001を台帳へ整合、診断台帳13例成功) | WP-01 | ID、Diagnostic、Tolerance、基本値型 |
| WP-03 | 重点検証済み(Codex、2026-11-04段階3。型付きUUIDと依存順序の一度検証。document/構造試験成功、1000線確定42.54→13.27 ms。全体検証は後段) | WP-02 | Document、Feature DAG、Command、Undo |
| WP-04 | 今回の微小角度の円・円弧投影はWindows全体・配布版検証済み・限定所有終了（Codex、2026-11-29、`6b0687f1`、`v0.1.0-20261129-update3`。幾何誤差の上限を条件に半径と指定平面を保つ。CTest197件、開発版・配布版UI各1,130件、従来CADの自己試験と通常起動2条件、正式EXEでER1実ファイルの左一覧・3Dの保存・再読込を確認）。今回の有限曲線/作図面交点と明示点入力接続は重点検証済み・限定所有終了（Codex、2026-11-27。コア4群116例成功。相手曲線・許容差・元曲線・保存形式を保持。全体/配布はUI接続後）。過去の記録: 進行中（Codex、2026-11-27。有限曲線と作図面の実交点、明示選択した曲線への点入力の接続を限定所有。geometry/CurvePlaneIntersectionとmodeling/SnapEngine、統合接続app/DrawingSessionと対応コア回帰を対象とし、既存許容差・曲線種類・保存形式を維持する。WP-08でのUI変更は重点検証後に所有を戻して行う）。過去の記録: 今回の厳密曲線区間と補正はWindows全体・配布版検証済み（Codex、2026-11-20、690d72163、v0.1.0-20261120-update1。CTest197件・開発/配布UI各1091件・従来自己試験・通常起動・公開ZIPの同一性を確認。初回の時間超過は保全し、新しい固定ソース・設定で全件を最初から実行。今回の限定所有は終了）。過去の記録: 今回の平面自由曲線オフセットは重点検証済み・限定所有終了（Codex、2026-11-19。既存signature内の私有近似/接続、46例と関連6群が成功。所有をWP-08のUI接続と実操作回帰へ移す。全体・配布版検証は待ち）。過去の記録: 交点計算の限定修正はWindows全体および配布版検証済み（Codex、2026-11-16、dbedf3634の公開更新1。円弧と直線/円/円弧/3次曲線の交点、スナップ・作図点・トリム経路、上書き後のER1複製の通常Windows操作を検証。事前9件、CTest197件（skip0）、開発版・配布版のUI各1032件、従来自己試験、配布版の通常Windows起動が成功。公開ZIPのタグ・コミット・サイズ・SHA256が一致。限定担当終了）。過去の記録: 今回の追加修正は全体検証済み(Codex、2026-11-07、481c845e5の更新4。PlanarWireOffsetの開いた直線/円弧鎖の接続保持とコア回帰のみ。修正前4件の不合格を保全し、修正後40コア例・関連6群・既存UI2件・添付84c/85b/86の中立断面→面→厚み→保存再読込が成功。事前9・CTest196・開発版697・配布版697・従来自己試験が成功。元205定義・既存グループを保全。公開API・保存形式・許容差・曲線種類は維持。添付屋根の接合・支持枠と型紙、WP全体の残件は未完成) | WP-02 | Curve/Wire/Chain、編集、数式 |
| WP-05 | 完了(v2_json / v2_zip / v2_document_file / v2_atomic_file。手書きのJSONとZIP。1バイト書き換えの総当たりも通す) | WP-03, WP-04 | `.kcd2` JSON/ZIP保存 |
| WP-06 | 今回の面内折返し補正はWindows全体・配布版検証済み、限定所有終了（学校PC、2026-12-06、公開更新2 `8c2863c0`。既存「面を整える」の許容・制御点削減・境界保持とER1の0.50 mm厚みを照合。CTest198件、開発・配布GUI各1,174件、通常起動4条件）。今回のWindowsマクロ衝突名の限定修正はビルドと構造検査16例で確認済み・所有終了（Codex、2026-11-27。計算は変更せずnearをwithinToleranceへ改名）。過去の記録: 進行中（Codex、2026-11-27。全体事前検査が検出した今回のnative補助変数名nearのWindowsマクロ衝突だけを修正する限定所有。計算・公開API・許容差は変更しない）。過去の記録: 今回の開口領域の限定修正は重点検証済み・所有終了（Codex、2026-11-27、bfa53fa1c。native境界の再切断を避け、新規支持面へ穴の曲線を拘束として渡し、失敗時も元のnative形状を変えない。核47例、関連CTest5群、共有ER1の実Ctrl選択・面確定・Undo/Redo・保存再読込が成功。全体・配布版ゲートは後段）。過去の記録: 進行中（Codex、2026-11-27。曲面開口の非公開native領域切出しと幾何回帰を限定所有。元曲面・外形・穴・未加工領域を保全し、許容差・公開signature・保存形式は変更しない。保存担当WP-05への誤った記録を訂正し、実際の担当領域である本WPへ記録を移した。JSON/ZIP実装には触れていない）。過去の記録: 今回の曲面切り出しは重点確認済み・限定所有終了（Codex、2026-11-13、877fef2e1、CTest3件・UI19件・添付同一形状で交差演算28.89→11.59秒）。過去の記録: 今回の支持範囲端の丸めへの限定実装は関連回帰確認済み(Codex、コア20件・関連UI10件・実UI361。同じ保存面から整形/オフセット/厚み/履歴/KCD2/STEP/型紙3形式が成功。微小な範囲外を含む偏差上限を評価し、実際の超過・不正境界の拒否、元境界/穴/向きと周期面の既存処理、許容差・公開API・保存形式を維持。限定実装の所有は終了、全体・配布版ゲートは待ちで、完成配布版とは扱わない。全車体製作とWP全体の残件は未完了)。過去の記録: 今回の切り分けた曲面の有効UV支持範囲処理は全体・配布版検証済み(Codex、2026-11-09、61e958af5の公開更新6。既存SurfaceRefit/Offsetの非公開処理と対応回帰のみ。コア19・関連UI10・実UI344d/345cの整形/直接オフセット/型紙3形式/厚み/履歴/KCD2/STEPが成功。使用範囲内の真の折れと不正境界の拒否、元データと穴・向き、周期面の既存処理、許容差・公開API・保存形式を維持。事前9・CTest197（skip0）・開発/配布UI各722・通常起動・従来自己試験とGitHubの対象コミット/最新タグ/ZIPサイズ/SHA256が一致。限定所有は完了。全車体の製作モデル・全型紙・実工作とWP全体の残件は未完了)。過去の完了記録: 今回の追加修正は全体・配布版検証済み(Codex、2026-11-07、4f260c258の更新5。今回の所有は既存SurfaceRefitの私有境界許容差と回帰のみ。修正前の2不合格を保全し、修正後は反転/回転・複数穴・実際の端点誤差拒否・球の極・実曲面の再構成→押し出し→STEPを含む17件が成功。実UI102/103/104bで再構成・保存再読込・方向押し出し・単独STEP出力が成功し、元219定義と原本を保全。最大境界許容差17.722651301→0.000056905mm。形状の偏差上限0.000073mm。公開API・保存形式・出力検査は変更しない。事前9・CTest196・開発版697・配布版697・通常起動・従来自己試験を通して更新5を公開し、GitHubの対象コミット・サイズ・SHA256も一致。前頭屋根の一定厚み/実製作・全模型は未完成。詳細はrefactoring-plan。従来の追加修正は全体検証済み: Codex、2026-11-07、0146cddafの更新3。既存オフセット面とC0折れ位置での製作境界採取の私有処理のみ。4本の新コア回帰・関連7群・回転/移動・実UI82/83と再読込が成功。2回の事前不合格を保全し、順番実行の事前9件・CTest196件・開発版697件・配布版697件・従来自己試験が成功。接合可能な折れた平面帯から穴・切り欠きを保つ中立面を通常UIで作れる。公開API・保存形式と既存の誤差・点数・深さ上限は維持。既存の全体検証済み記録: 無効面拒否と転送診断は2026-11-06の4ef46c1dd更新4。帯の対応を保つ生成修正はWP-10。f53a24e5aまでの再近似も検証済み。WP全体の既存残件と添付車体の製作用屋根・近似・型紙の未完成は維持する) | WP-03, WP-04 | OCCT evaluator、GuideSurface |
| WP-07 | 統合候補固定・追加UI後の全体検証待ち（自宅PC、2026-12-09。オーナーの全修正統合指示に基づき、自宅の通常押し出し・透過切替と学校のコミット済み接触停止修正の統合、実ER1再現、Windows全体・配布版検証と一つの起動版への導入を限定所有。学校の未コミット作業、公開API・許容差・保存契約は変更しない）。既存記録: 押し出し可能領域の初回待ちの限定実装はWindows全体・配布版検証済み、限定所有終了（自宅PC、2026-12-07、ソース `0a64b2a24`、CI `47759527503`。CTest199件、開発・配布画面各1,182件、通常起動4条件。実ER1コピーの初回は同一ランタイム各1回で18.128→10.717秒、3,268領域の形・穴・元ID・順序は全バイト一致。自宅の試験済み配布物1,009ファイル・ランタイム・通常Windows起動・版別リンクも照合）。学校の接触停止カーネル・公開API・保存形式・許容差は変更していない。WP-08段階計測も所有終了。学校は優先指示と自宅の追加押し出しBRepを受領済み。おでこの全対象、境界面3の自動6対象と自宅7対象を製品操作から確定し閉STLへ出す問題は未完了。自宅の掃引材料外形は核14件・既存solid/thicken_quality・事前整合9群までWindows重点確認済み（2026-12-06、67c6915c0）。WP-08の警告UI3件・関連51件を固定。全UIの260件中1件で未対応面の読込時間退行を検出し、入口の修正後は当該読込と警告UIの4件が成功、追加の核15件目と全体・配布ゲートは未実施。オーナーの追加指示により学校PCへの引継ぎを依頼し、自宅の実装・重い実行を固定する。受領までは引継ぎ完了としない。任意のトリムを全周へ補完せず、符号付き法線区間・向き・剛体変換・穴とSTEP/STLを照合した限定所有。学校の接触停止・STEP診断へ同時変更しない。一般自由曲面の焦点折返しとER1・全体配布は未完了。既存担当記録: 厚みの自己交差診断カーネルは重点確認済み（学校PC、2026-12-06。ER1の内外0.50 mmと0 mm拒否）。接続はWP-08へ。ER1左オデコ外側1.00 mmの自動接触停止は診断表示を優先する間は保留（学校PC、2026-12-06）。Windows公開更新5とネイティブの4接触対象で確定不可を再現。自己交差検査の既存解析用分割の調査は保留（128条件一致、成立126形状の全バイト一致。面により遅延あり）。トリム付き曲面厚み補正の境界判定再利用はWindows全体・配布版検証済み、限定所有終了（学校PC、2026-12-06、公開更新5、`a89d1924`）。ER1の128条件、成立126形状の全バイト、38補正の計時、CTest 198件、開発・配布GUI各1,174件、通常起動5条件を確認。ER1左オデコ外側0.10 mmの反対面補正はWindows全体・配布版検証済み、限定所有終了（学校PC、2026-12-06、公開更新4、`64ef5ef2`）。元の外周と開口、保存・再読込、STEP、閉じたSTL、56面128条件、CTest 198件、開発・配布GUI各1,174件、通常起動5条件を確認。ER1の尾灯まわりの内向き反対面補正はWindows全体・配布版検証済み、限定所有終了（学校PC、2026-12-06、公開更新3、`4d154f18`）。四辺面14・15を内側0.30 mmで補正し、元面・既存定義の保持、STEP・STLと外観、56面128条件、CTest 198件、開発・配布GUI各1,174件を確認。閉じた周期曲面の体積積分再利用は進行中（Codex、2026-11-29。面ごとの積分の再利用と数値・ネイティブ同一性および拒否条件の回帰を限定所有）。曲面屋根のSTL境界調査は進行中（Codex、2026-11-29。メッシュに開いた辺を生む加工前後の実形状を限定調査。保存形式、公開APIと閉鎖検査を維持）。閉じた周期面の体積計算と引き算の入力保全はWindows全体検証済み・今回の実装所有終了（`a1bba41e`、公開更新8。CTest197件、開発・配布UI各1,131件、右前照灯と標識灯、通常起動2条件、自宅読込）。過去の記録: 今回の立体検査計時は限定所有終了（Codex、2026-11-13。体積再積分の省略・自己交差候補の絞り込みは、添付由来2形状で一貫した速度改善を確認できず両方撤回。製品変更なし。詳細はrefactoring-plan参照）。過去の記録: 今回の厚み補正限定所有は重点検証済み・担当終了(Codex、2026-11-12、6c973c2dd。事前9、関連CTest3、配置回帰、添付実UI8の補正下見/確定/UndoRedo/KCD再読込/STEP/STLが成功。元面保持9点、既存12メッシュ保持、法線厚み・位置偏差の明示を確認。厳密分割＋結合の部分欠落試作は不採用。全体・配布版ゲートはWP-08選択経路の作業後。公開API・保存形式・1e-8精度と安全検査を維持。限定実装の所有をWP-08へ移し、WP全体の過去残件は維持)。進行中（Codex、2026-11-12。WP-08の限定実装を重点検証し、既存上面厚み生成・非公開解析と関連回帰の調査へ戻る。WP-08へ同時実装しない。現在の添付入力は拒否を再現済みで未修正）。過去の着手記録: 進行中(Codex、2026-11-12。上面3D曲面の0.5mm厚み、既存private厚み生成/質量特性解析と回帰に限定。公開API/保存形式/元面/許容差/安全拒否を維持。受入はrefactoring-plan参照)。過去の記録: 今回の切断平面の体積基準点の限定実装は関連回帰を確認済み(Codex、2026-11-09。元の局所点を切断平面へ投影し、元形状・両側・既存の準備済み形状を同じ点で積分する。分割・形状・判定値・許容差と他の測定の既定処理、公開API・保存形式を維持。修正前は追加回帰だけ失敗し既存8件は成功。修正後はコア9件・HP-SHのUI7件と実UI382の左右/二領域の面取得・平板押し出し・保存/履歴/KCD2/STEP/型紙3形式が成功。3位置×反転×回転/移動を確認。限定所有は終了し全体・配布版ゲートは未実行。実UI382の左断面の境界標本上限は別件として保全し調査中)。今回のBoolean体積基準点の限定実装は関連回帰を確認済み(Codex、2026-11-09。非公開なOffsetVolumeの比較基準点指定だけを追加し、Booleanの入力と結果へ同じ局所点を渡す。既定の他測定、形状、判定値、安全検査、公開API・保存形式を維持。修正前は追加した5層回帰だけ失敗し既存18件は成功。修正後はコア19件・関連UI5件・実UI367の結合/保存/Undo/Redo/KCD2/STEPが成功。逆順・回転・(1000,-2000,3000) mmへの移動を含む。さらに遠い配置の品質検査と実UI365の分割体積差は別件として証拠を保全。限定実装所有は終了し、支持範囲端の修正と合わせた全体・配布版ゲートは未実行。更新6までの公開検証は維持)。過去の記録: 今回の単一ソリッドのコンテナ処理修正は全体・配布版検証済み(Codex、2026-11-09、86a0c3b2aの公開更新2。重点Boolean18件・実UI232/233・native材料/穴/元70定義の保全に加え、事前9・CTest197（skip0）・開発/配布UI各719・通常Windows起動・従来自己試験が成功。GitHubのタグ・対象コミット・最新タグ・ZIPサイズ/SHA256も一致。公開API・保存形式・UI仕様・安全検査と許容差は維持。限定所有は完了。車体全体の製作近似・全型紙とWP全体の残件は未完了)。過去の記録: 結合済み曲面の平面分割と私有STEP実範囲照合は全体・配布版検証済み(Codex、cf7a75faaの更新9、事前9・CTest197・開発UI714・配布UI714・通常起動・従来自己試験・GitHub同一ZIP照合が成功。この限定所有は完了。車体製作モデルと全型紙、WP全体は未完了)。過去の記録: 2026-11-08の結合済み曲面の平面分割と私有STEP範囲照合は重点検証済み(5607e0a75、native回帰・実UI186/187/188b/189b/190。全体・配布版ゲート待ちで、この限定実装の所有は終了)。過去の記録: 追加の隣接曲面ソリッドの足す処理は進行中(Codex、2026-11-08。実UI181の180秒上限を保全し、既存Booleanの私有計算の計測・高速化・回帰だけを限定所有する。公開API・保存形式・安全検査は維持)。 今回の平面終端への閉鎖修正は全体・配布版検証済み(Codex、2026-11-08、5372c60a2の更新1。既存BuildExtrudeToFaceの非公開処理と回帰に限定。元の曲面と3D境界を保ち、終端平面に境界が接しても正の体積を閉じられる。複数穴・円筒・斜面/斜め方向・移動反転・有限穴拒否・添付左右を含む8回帰と関連7群、実UI109/110/111bを照合。事前9・CTest197・開発UI701・配布UI701・通常起動・従来自己試験が成功し、公開ZIPのコミット/サイズ/SHA256も一致。密な曲面同士のBoolean生成とWP全体の残件は未修正のまま継続。公開API・保存形式は増やさず、安全検査を維持する。公開更新5の実UI106で密な曲面部品の接合が180秒停止。単独の両部品は出力品質検査に通り、重なる内側点があるのに素のnative共通演算は空になる。元形状・穴・向き・誤差予算・体積整合・閉鎖/自己交差の安全検査、編集上の操作単位と公開API/保存形式を維持して修正する。詳細はrefactoring-plan。前回の厚み修正は全体検証済み: Codex、2026-11-06、90882f712の修正をf53a24e5aの更新3で検証。内部停留点・方向別の速度・C0の片側法線を修正。品質31件と全体ゲートが成功し、元面とnative安全検査を維持。添付屋根の真に法線が一意でない角の一定厚みは未対応で、強制成功にはしない) | WP-06 | Part作成、押し出し、Boolean、Subshape |
| WP-08 | 進行中（自宅PC、2026-12-09。追加依頼の左ペイン展開状態の保存・復元を既存ツリーと文書UI拡張で限定所有。WP-07の統合候補は固定し、公開API・形状・許容差・履歴と原図を保持する）。既存記録: 押し出し候補領域の初回待ちの段階計測・表示経路は段階計測は実図面の画面再生で確認済み・今回の限定所有終了（自宅PC、2026-12-07）。左一覧の一括操作の応答停止の限定修正はWindows全体・配布版検証済み、今回の限定所有終了（自宅PC、2026-12-07、実装3ad080fd8、CI 47684892136。CTest199件、開発・配布画面各1181件、通常起動4条件に合格。複数選択・折り畳み・表示切替・子グループへの72本移動と操作支援の行対応、形・ID・履歴・保存再読込を確認。自宅は1009ファイルと新規リンクを静的照合し、使用中CADと原図面を保全。学校WP-07の核とWP全体の残件は維持する）。既存担当記録: 掃引材料外形の警告接続はWindows重点確認済み（自宅PC、2026-12-06、codex/v2-wp07-swept-material）。新規3画面試験、関連既存51条件、事前整合9群が成功。worker・下見キャッシュ・確定・独立保存・選択と左一覧へTHK-010を引き継ぎ、スクロール外の警告欄と製作注記を確認した。元形状・核・保存形式は変更せず、通常起動・全体・配布検証は未実施。限定所有は重点確認済みの画面接続までとし、次の核の所有移動前は変更を固定する。既存担当記録: 厚みの自己交差診断表示とPNG保存は進行中（学校PC、2026-12-06。既存厚み棚と診断の表示・保存・実操作回帰に限定）。進行中（Codex、2026-11-29。単独の距離指定押し出しだけに影響する元ワイヤー1本の履歴操作を限定所有。部分再生成とER2実ファイルの即時表示、履歴、保存・再読込、速度を照合）。過去の記録: ER1大きい外枠の窓はWindows全体・配布版検証済み（Codex、2026-11-29、`3f2d1700`、`v0.1.0-20261129-update6`。CTest197件、開発・配布UI各1,131件、両選択・再読込・不完全な穴の拒否、既存5面を確認）。過去の記録: オフセット一覧更新はWindows重点検証済み（Codex、2026-11-29、625f4615。CTest6件、UI113件、通常起動2条件。大きい外枠の優先により単独の全体ゲートは停止し、次の正式候補へ引き継ぐ）。過去の記録: 数値編集はWindows全体・配布版検証済み（Codex、2026-11-29、`a20ed619`、`v0.1.0-20261129-update5`。CTest197件、開発版・配布版UI各1,131件、通常起動2条件、ER2実モデルの左一覧・3D・保存再読込・ネイティブ比較に成功）。過去の記録: オフセット棚の重複削減はWindows全体・配布版検証済み（Codex、2026-11-29、`b02bf505`、`v0.1.0-20261129-update4`。CTest197件、開発版・配布版UI各1,131件、通常起動2条件。ER1斜め投影の下見と確定252.29→70.70 ms）。過去の記録: 進行中（Codex、2026-11-27。点対象UIと元輪郭選択は関連Windows UI64件と共有ER実円弧の2例で重点検証済み。全体・配布版ゲートと実UIでのER模型製作は未完了。WP-04から戻り、明示点対象のTab/右候補とプレビュー/クリックの一致、面の元輪郭選択の一般化、共有ERのUIモデリングと製作近似を限定所有。core変更は行わず、必要なら再び所有を移す）。過去の記録: 今回の点指定精度と近似候補の限定修正は重点検証済み・所有中断（Codex、2026-11-27、18bc79718 / 423092f00、点入力UI11件・近似UI21件成功。全体・配布版は後段）。次にWP-04の交点とスナップ接続を限定所有する。過去の記録: 進行中（Codex、2026-11-27。共有ER1_2の窓面を輪郭曲線上の交点から通常UIで作る操作、頂点の一致と平面性の確認、製作近似へ進む入力・表示を限定所有。座標入力や診断コードによる形状注入で完成モデルを作らず、GUIの線・点・面の指定を記録する。額と前面下部は少数の曲げ板を近似機能から作り、積層へ置換しない。元の外形・UUID・原本を保全。計算核や製作核に修正が必要なら先に該当WPへ所有を移す）。過去の記録: 今回の曲面開口・投影既定・作図先表示・強拡大の円弧描画の限定修正は全体・配布版検証済み（Codex、2026-11-27、b5dd97dd8、v0.1.0-20261127-update1。核47例・関連5群・重点UI64件・非表示3例と共有データの更新後、事前9・CTest197（skip0）・開発/配布UI各1097・従来自己試験・通常起動2経路・公開ZIPの同一性を確認。円弧の旧描画ずれ0.004027mmを再現し、点入力UI10件・表示UI7件・共有交点1例の重点検証後も全体で確認。作業面6と下側輪郭の3.5mm高さ差を実データで照合した。原本を平面化せず、非共面の四辺面と接平面の違いを案内。最初の事前失敗・途中中断・排他失敗は保全した。今回の限定所有は終了し、WP全体の別の残件は維持する）。過去の記録: 進行中（Codex、2026-11-27。強拡大時の円弧表示と実交点の位置差、同一円弧の二重表示、および曲線交点の入力を限定調査。固定90度ベジェ描画と真の円弧の偏差を画素・実クリックで検査し、ズーム依存描画精度を修正する。原本・曲線定義・UUID・未編集線を保持。全体dは追加報告を受けて中断し公開根拠にしない。計算核の変更が必要なら先に所有を移す）。過去の記録: 進行中（Codex、2026-11-27。ユーザーの実操作で面とオフセット位置が一致しない追加報告を受け、配布ゲートbを中断して面作図・オフセットの私有UIと複数入力回帰へ戻る。画面は接平面の面(四辺面)6で、保存済みの複製には未収録のため現在の保存状態を依頼した。位置の再現、面/作図面の識別、部分・全輪郭、下見と確定、元形状と履歴を受入にする。未完了のゲートは公開根拠にしない）。過去の記録: 進行中（Codex、2026-11-27。投影の編集可能既定と開口面のUI64件・共有2モデルの確認を終え、今回の限定所有を全体・配布版検証と操作説明へ戻す。初回全体はnative変数名の事前検査失敗として保全し、改名後の固定入力で新たに全件検証する）。過去の記録: 今回の限定実装と重点UI64件・共有2モデルの3D/左一覧入力回帰は成功し、所有をいったん終了（Codex、2026-11-27、6ecc10798。全体事前検査が今回のnative変数名を拒否したためWP-06へ所有を移して修正する。全体・配布ゲートは未完了）。過去の記録: 進行中（Codex、2026-11-27。WP-06の核修正を終え、このWPの実入力回帰、共有ER1_2の穴付き面、投影出力の編集可能既定と操作説明へ限定所有を戻す。元の面・線・UUID・参照・履歴を保全し、公開API・保存形式を変えない）。過去の記録: 今回の曲面開口は調査・再現経路を限定検証して所有をいったん終了（Codex、2026-11-27。共有ER1の実Ctrl選択で4.567012mm拒否を再現。元支持曲面への標本距離は外形9.64e-8mm・穴0.000159mmだがnative切出し後に0.010932mmとなる。WP-06の非公開切出し計算へ所有を移す。投影ワイヤ既定と最終UI回帰は後段で再開）。過去の記録: 進行中（Codex、2026-11-27。共有ER1の曲面外形とライト開口の「面にする」入力・支持面選択・操作回帰、および面投影の編集可能ワイヤ既定を限定所有。外形・穴の位置と元面の曲率、未選択形状・UUID・Undoを保全。幾何核に変更が必要なら先に所有を移す。公開API・保存形式・他WPは変更しない）。過去の記録: 今回の面作図・元ワイヤ直接編集・曲線入力はWindows全体・配布版検証済み（Codex、2026-11-20、690d72163、v0.1.0-20261120-update1。CTest197件・開発/配布UI各1091件・従来自己試験・通常起動・公開ZIPの同一性を確認。初回の時間超過は保全し、新しい固定ソース・設定で全件を最初から実行。今回の限定所有は終了）。過去の記録: 今回の元ワイヤ直接編集は限定実装・重点検証を終了（Codex、2026-11-20、daa2ceab7。全体試験は配布UI1073件成功時に総時限1800秒へ到達し未完了。限定所有をWP-12の検証時間枠の更新へ移す。最終全体・配布版検証は待ち）。過去の記録: 今回の自由曲線オフセット表示・回転面の3出力UIは実装と重点検証済み（Codex、2026-11-19）。WP-04の計算実装を同時に変更せず、私有UIと実操作回帰に限定。全体・配布検証の結果は `docs/development/curved-offset-revolve-20261119.html` に記録する。WP全体の未完了事項は保持。 視点の正対・逆対、画面の水平線、グリッド角度の数値と2点指定を限定実装し、Windows全体・配布版を検証済み（Codex、2026-11-17、ee37d7b5d、公開更新1 v0.1.0-20261117-update1）。斜めのフェイス・始点からカーソルへ伸びるガイド・1000×700の作図系画面・回転後のスナップを確認。CTest197件（skip0）、開発版・配布版のUI各1035件、従来自己試験、配布通常起動、GitHubのZIPとコミットの照合が成功。限定所有は終了。過去の記録: 小画面のツールバーとモニター移動、作図点の変形を限定実装し、Windows全体・配布版を検証済み（Codex、2026-11-15、964cf2f98の公開更新1（v0.1.0-20261115-update1）。拡大率100/125/150/200%の道具帯入口、実2画面の移動、3Dビュー・左一覧の作図点指定、狭い厚みパネルの結果表示を確認。全体CTest197件（skip0）、開発版と配布版のUI各1031件、従来自己試験、通常Windows起動が成功。GitHubのタグ・対象コミット・最新タグ・ZIPサイズ・SHA256が一致。限定所有は終了）。過去の記録: 今回の限定所有: 実装・重点検証済み、全体・配布版検証へ移行(Codex、2026-11-12。追加UI270件を含む成否と配布結果の追記先はdocs/development/tool-selection-routes-20261112.htmlとrefactoring-plan先頭。全ツール/入力モードの3D・左一覧からの対象入力・追加解除・役割保持・切替の試験、既存Viewport選択入力の私有分離と修正及び回帰に限定。WP-07厚み担当は6c973c2ddの重点成果で終了。曖昧な部分要素を推測せず、各役割の有効/不正入力理由を検証する。対象・受入はrefactoring-plan先頭。公開API/保存形式/幾何は変更しない)。今回の面Undo再生成の限定修正は全体・配布版検証済み（Codex、2026-11-12、b2025a11bの更新2を公開。事前9・CTest197 skip0・開発/配布UI各735・従来自己試験・通常起動2経路とGitHub対象/最新タグ/サイズ/SHA256照合が成功。実添付Undo63.402秒から0.457/0.473秒、再生成成功、既存12可視形状のメッシュと元393定義が一致。下見中のUndoと辺ID/native所有も保持。限定所有は完了し、上面厚みはWP-07で継続する）。過去の記録: 限定修正はWindows全体・配布版検証済み(Codex、2026-11-12、4c08627c9。複数点指定の実マウス経路、3D参照位置とホバー/取消/切替を修正。事前9・CTest197(skip0)・開発/配布UI各734・従来版自己試験・配布通常起動・最新添付モデルの通常/拡大等角UI再生各7が成功。公開更新1。公開API/保存形式/元形状を維持。限定所有は終了、WP全体は未完了。詳細はrefactoring-plan)。過去の記録: 限定修正はWindows全体・配布版検証済み(Codex、2026-11-10、582b48681。治具/シェル/立体面取り/曲面押し出しの生成境界と混合曲線の通常/Ctrl/候補選択を修正。事前9・CTest197(skip0)・開発/配布UI各728・従来版自己試験・配布通常起動・添付由来モデル8試験が成功。公開更新1。公開API/保存形式/元形状と参照/対応レールは維持。限定所有は終了、WP全体は未完了。詳細はrefactoring-plan)。過去の記録: 重点検証済み(Codex、2026-11-10、8c3adca27。厚みの新規境界の私有生成接続・滑らかな曲線の選択と回帰だけ。追加回帰・厚みUI16件・面UI19件・事前9件、添付由来の実Ctrlクリック/削除/履歴/保存と重点版の通常起動が成功。利用を急ぐ指示に従い重点版を案内。全体・配布版ゲートは未実行で、正式配布完了とは扱わない。密な3D境界からの面再生成は公開更新7でも時間上限となり残件。公開API・保存形式・元面/ソリッド/既存UUIDは維持。詳細はrefactoring-plan参照)。過去の記録: 今回の軸に近い平面の姿勢変換と既存配置欄の保持精度/X・Y・Z識別の限定修正は全体・配布版検証済み(Codex、2026-11-09、f78387e85の公開更新3。事前9件、CTest197件（skip0）、開発版・配布版UI各720件、通常Windows起動と従来自己試験が成功。GitHubのタグ・対象コミット・最新タグ・ZIP 76,019,288バイトとSHA256も照合した。公開API・保存形式・元の曲線/穴/座標・安全拒否は維持。限定所有は完了。全製作モデル・全型紙とWP全体の残件は未完了)。今回の着手・重点記録: 重点検証済み(Codex、2026-11-09。軸に近い平面の私有姿勢変換と既存配置欄の入力精度・X/Y/Z識別を修正。回帰の修正前失敗/修正後成功、関連5試験群、実UI244/245/248b/251で原寸出力・元70定義・配置・一枚の平板への接合と履歴/STEPを照合。今回の限定実装の所有は終了。UI720件の全体・配布版検証と公開は後段、公開済みは更新2。DXF外部読み込みの不正は別件としてWP-11へ移り、全形式・全製作モデルの完了とは扱わない)。過去の記録: 今回の出力形式保持と設定表F2の限定UI修正は全体・配布版検証済み(Codex、2026-11-09、94dfb4405の更新1。重点2件・関連28件・構造検査・実UI214bに加え、事前9・CTest197（skip0）・開発/配布UI各719・通常Windows起動・従来自己試験が成功。GitHubのタグ・対象コミット・最新タグ・ZIPサイズとSHA256も一致。元モデルと明示対象の範囲、出力内容を保ち、公開API・保存形式・幾何計算は変更しない。限定所有は完了。車体全体の製作モデル・全型紙とWP全体の残件は未完了)。過去の着手記録: 進行中(Codex、2026-11-08。出力後の暗黙対象数更新で選択形式までSTLへ戻る経路と、設定表F2が部品名変更へ渡る経路。V2ExportDock・既存ParameterDockの私有UIと回帰だけを限定所有し、出力内容・公開API・保存形式・幾何計算を変えない。受入はrefactoring-plan参照)。過去の記録: 独立フェイス抽出と型紙出力の私有UI接続は全体・配布版検証済み(Codex、cf7a75faaの更新9、関連27件・実UI191b/192/193、事前9・CTest197・開発UI714・配布UI714・通常起動・従来自己試験・GitHub同一ZIP照合が成功。この限定所有は完了。製作モデルと全型紙、WP全体は未完了)。過去の着手記録: 進行中(Codex、2026-11-08。独立フェイス抽出の不要な全体再計算と一時native所有、製作部材を選んだ原寸出力の対象解決、共通一覧の実入力回帰という既存Qt UIの私有接続だけを限定所有。公開コアAPI・保存形式・幾何精度を変更せず、WP-07へ同時着手しない。受入と実UI186/188の再現はrefactoring-plan参照)。過去の記録: 今回の限定所有は全体・配布版検証済み(Codex、2026-11-08、96af889dfの更新6を公開。シェル/平面分割の確定中の下見寿命、1再計算内の両側共有と未使用形状解放、削除済みnative対応表整理、窓終了時の解放。追加4回帰と関連163件、実添付由来160/161で分割直後・保存/実Ctrl+Z/Y後の両側STEPと片側削除後の再読込/STEPが成功。元の定義・ID・原本を保持。事前9、CTest197、開発UI710、配布UI710、通常起動、従来自己試験が成功し、GitHubのコミット/タグ/最新タグ/ZIPサイズ/SHA256も一致。38399ca8bの作業平面数値欄検証も含む。限定所有は完了。製作近似と全型紙、WP全体の残件は未完了)。過去の着手記録: 進行中(Codex、2026-11-08。今回の所有は削除済み部品/形状ガイドの私有native対応表整理（片側削除後の再読込JOB-001を再現）、既存シェル/平面分割の確定中の下見寿命と、1回の再計算内だけで両側を共有して残りを解放する私有UI接続・実UI回帰に限定。添付由来159bは保存/実Ctrl+Z/Y/両側STEPが成功したがKER-M002通知が残る。確定直後、取消/再実行、保存再読込で実形状・体積・周辺とnative所有数を照合し、検査・公開コアAPI・保存形式は変更しない。作業平面欄の識別名38399ca8bは重点検証済みで次の全体ゲートに含める)。直前の限定所有: 進行中(Codex、2026-11-08。今回の所有は既存の作業平面の通過点・法線・横方向欄への一般的な識別名と実入力回帰に限定する。無効値の拒否、有効値の確定、実正対、保存再読込を通常のUI入力で確認し、代入APIや視点設定で操作を代替しない。公開API・保存形式・幾何計算を変更せず、WP-07へ同時着手しない。任意ギズモ再生の追加は範囲外)。直前の完了記録: 今回の部品追加/取消の限定修正は全体・配布版検証済み(Codex、2026-11-08、da8957fe0の更新5を公開。事前9、CTest197、開発UI705、配布UI705、通常Windows起動、従来自己試験が成功し、GitHubの対象・最新タグ・ZIPサイズ・SHA256も一致。公開配布版の実UI156でも元139の保存→Ctrl+Z/Y→STEPが成功し、Undo2.0709秒、Redo11.9400秒、元の全定義とIDを維持。限定所有は完了。製作用近似と全型紙は未完成)。過去の記録: 進行中(Codex、2026-11-08。現在の所有はこのWPの部品追加・取消で不要な全体再計算を避ける私有UI接続と回帰に限定する。実UI140bの保存後Undoは83→82部品へ戻ったが66.35秒かかり、続くRedo中に180秒上限へ達した。共通の元形状・許容差・依存が変わらない追加/削除だけを再利用候補とし、変更した元形状・面・製作モデル・不明な状態は従来の全体再計算へ戻す。公開コアAPI・保存形式・形状精度を変えず、WP-07の製品幾何変更へ同時着手しない。前回の保存後Undo維持は全体・配布版検証済み(Codex、2026-11-08、2d45f9234の更新4)。追加回帰と関連55件、実UI146の保存→Ctrl+Z/Y→STEP、事前9、CTest197、開発UI703、配布UI703、通常Windows起動と従来自己試験が成功し、GitHubのコミット・ZIPサイズ・SHA256も一致した。長い履歴の速度問題と模型・製作用近似・全型紙は未完成のまま保持する。過去の記録: 前回の非表示入力の限定修正は全体・配布版検証済み(Codex、2026-11-08、4dd66a4c9の更新3。非表示で明示選択された元線だけを私有計算シーンへ補い、Auto判定と役割表示を接続。可視入力ではシーン複製なし。実添付由来の134で元287定義と表示を保全。追加1件を含む7件、事前9、CTest197、開発UI702、配布UI702、通常起動、従来自己試験が成功。公開ZIPのコミット・サイズ・SHA256も一致。今回のWP-08所有は完了し、次はWP-07の既存曲面立体化・非公開調査へ戻す。過去の記録: 2026-11-08。所有はこのWPの曲線から近似面UI・自動判定の入力解決と回帰だけに限定した。WP-07の密な曲面の読み取り専用調査はいったん止める。添付由来の実UI132で、左一覧から選んだ非表示の元線が自動判定で解決できず、確定不能になる経路を再現した。選択した線だけを計算用コピーで解決し、表示状態・入力形状・公開API・保存形式を変えずに修正する。既存の全体検証記録と未完了事項は保持する。前回記録: 2026-11-07。任意取消リプレイの限定確認は重点5件と実添付UI108で成功し、現在の所有をWP-07の既存Boolean核・非公開解析の調査へ戻す。UI108は624ms生存中の計算を見えるボタンから取消し、線作成/Undo後の225項目と元ファイルを維持。追加試験バイナリは全体検証済み更新7ではない。小部品のBoolean4接続は548c541fdで修正し、事前9・CTest196・UI701×2・従来自己試験・通常起動を通して更新7を公開済み。密な曲面の幾何生成は未修正。以前の私有UI/Viewport表示修正、e916b30c7のchooser解除・大量一覧選択・生成物分類、9c1018744の折り曲げ帯の所有者に従う非表示・親グループ・局所表示・選択ズームも全体検証済み。過去不合格とWP全体の残件は維持し、36mm車体の屋根・製作用近似は未完成) | WP-03, WP-04 | Qt shell、作図、snap、grid、測定、view |
| WP-09 | 今回の短い滑らかな境界ノット区間の限定実装は関連回帰を確認済み(Codex、2026-11-09。既存C1区間で深さ上限に達した辺だけ、未採用標本と計数を戻し、native CN区間で一度再試行する。通常成功経路、深さ20・面全体20000点・許容差、元形/穴/切り欠き・公開API・保存形式を維持。修正前は追加回帰だけ失敗し5件成功。修正後はコア6件、関連CTest2群、HP-FABのUI10件とHP-OUT23件、実UI388の型紙3形式/Flat Wire・面・厚み・保存履歴/KCD2/STEPと実UI389の残り12工程が成功。拡縮/回転/反転と3000ノットの直線で不要な標本増殖を確認。限定実装所有は終了し全体・配布版ゲートは未実行。全車体製作・全型紙・実工作は未完成)。今回の穴のない曲面の材料境界provider・方式分岐の限定修正は全体・配布版検証済み(Codex、2026-11-09、83b6248a6の更新5。コア15件、関連UI41件、同じ保存中立面の実UI303で型紙3形式・輪郭・面・厚み・保存/Undo/Redo・KCD2/STEP・再読込が成功。完全矩形の帯近似の形/姿勢/偏差・従来経路を保ち、穴/切り欠きと不正領域拒否を維持。途中の性能退行は計測して修正し、事前9件、CTest197件（skip0）、開発/配布UI各721件、通常Windows起動と従来自己試験が成功。正式publish後にGitHubのタグ・対象コミット・最新タグ・ZIPサイズとSHA256も照合した。公開API・保存形式・元形状/穴/寸法・許容差は維持。限定所有は完了。全製作モデル/全型紙・細分化の軽量化とWP全体の残件は未完了)。過去の完了記録: 今回のepsilon付近の材料境界切断・接続の限定修正は全体・配布版検証済み(Codex、2026-11-09、5be3b4998の公開更新4。境界/穴の13件、元面/近似外面/中立面のU/V、実UI270d/281の型紙・厚み・保存/Undo/Redo・KCD2/STEP・再読込に加え、事前9件、CTest197件（skip0）、開発/配布UI各720件、通常Windows起動と従来自己試験が成功。GitHubのタグ・対象コミット・最新タグ・ZIPサイズとSHA256も照合済み。公開API・保存形式・元面/穴/寸法と不正入力の拒否は維持。限定所有は完了。生成物の細分化/軽量化・全製作モデル/全型紙とWP全体の残件は未完了)。今回の着手・重点記録: 進行中(Codex、2026-11-09。今回の所有はオフセットした有効曲面のUV材料境界を近似へ渡せない実UI270/270b/270cの限定調査・修正。既存provider・材料領域の非公開処理と回帰だけを対象にし、公開API・保存形式・元面/穴/寸法と不正領域の拒否を維持。受入と切り分け範囲はrefactoring-plan参照。公開更新3の全体・配布版ゲートは完了済みで、この新件と全車体製作/全型紙は未完了)。従来のコアゲート完了(v2_fabrication / v2_pattern / v2_panel_strategy / v2_opening_clip / v2_assembly / v2_closed_loop / v2_freeze_state) | WP-06, WP-07 | 製作近似コア、型紙、組立solver |
| WP-10 | 今回の独立KCD2合成先の私有検証修正は全体・配布版検証済み(Codex、2026-11-08、bc1ae78ceの更新10。事前9・CTest197・開発/配布UI各717・通常起動・従来自己試験が成功。実UI197dで19層を合成・再読込し、元形状とのnative体積・実範囲・交差による形状差は全て0。実UI201の19部品STEPとGitHub同一ZIP照合も成功。原本の生データ・既存定義/ID/資産と実変更拒否を維持し、公開API・保存形式・worker転送形式・幾何計算は変更しない。限定所有は完了。車体の全製作モデル・全型紙とWP全体は未完成)。過去の記録: 追加の独立出力と既存KCD2の合成UIは全体・配布版検証済み(Codex、2026-11-08、29879051fの更新7。事前9・CTest197・開発/配布UI各713・通常起動・従来自己試験が成功。実UI168/170とGitHub照合も成功し、この限定所有は完了。AT-EXP-017)。従来は全体検証済み(今回の固定生成のレール対応、Codex、2026-11-06、4ef46c1dd。添付模型の左右16面の生成・保存再読込、関連UI97件に続き、事前9件・CTest195件・UI692件×2・従来版自己試験・通常起動が成功。更新4を公開。部材3の0.1mm厚みは成功、部材1は安全拒否で製作モデルは未完成。現在の所有は同じ私有生成接続のみ。Claudeの既存作業記録とWP全体の残件は維持し、公開APIは変更しない) | WP-08, WP-09 | 部品/製作/出力UI接続 |
| WP-11 | 今回の曲線付きDXFの版・mm単位・必須サブクラスと固有ハンドルの限定修正は全体・配布版検証済み(Codex、2026-11-09、f78387e85の公開更新3。事前9件、CTest197件（skip0）、開発版・配布版UI各720件、通常Windows起動と従来自己試験が成功。GitHubのタグ・対象コミット・最新タグ・ZIP 76,019,288バイトとSHA256も照合した。公開API・保存形式・元の曲線/穴/座標・安全拒否は維持。限定所有は完了。全製作モデル・全型紙とWP全体の残件は未完了)。今回の着手・重点記録: 進行中(Codex、2026-11-09。実UI252の曲線付きDXFが外部読み込み器でAcDbSpline欠落として拒否される経路。既存DXF writerと出力回帰だけを限定所有し、曲線種・制御点/ノット/方向/座標/レイヤー・原寸・非平面拒否を維持。版とmm単位・必須構造を公式仕様と外部読み込みで照合する。公開API・保存形式・製品依存は変更しない。受入はrefactoring-plan参照)。過去の記録: 重点検証済み(Codex、2026-11-07。今回の限定調査は終了・製品コード変更なし。実UI98とnative回帰で前頭屋根の厳密厚み拒否を再現。平面の境界積分への切替も曲面の1e-8精度を満たさず不採用。元曲面の内部境界で両側法線の角度差約0.051754radが残ることを段階的に確認。既存31件＋表裏/方向反転・元面保持の拒否回帰1件が成功。前頭屋根の厚みと模型は未完成で、修正完了や新配布版とは扱わない。公開済み段階15と更新4までの全体検証記録、WP全体の未完了事項は維持する。詳細はrefactoring-plan参照) | WP-05, WP-07, WP-09 | STL/STEP/SVG/DXF/PDFと保存統合 |
| WP-12 | 今回の1091件の全件試験総時間枠はWindows全体・配布版検証済み（Codex、2026-11-20、690d72163、v0.1.0-20261120-update1。CTest197件・開発/配布UI各1091件・従来自己試験・通常起動・公開ZIPの同一性を確認。初回の時間超過は保全し、新しい固定ソース・設定で全件を最初から実行。今回の限定所有は終了）。過去の記録: 今回の全件UI総時間枠の限定実装・重点検証は終了（Codex、2026-11-20、a5862d5dc。1091件の開発/配布試験に総上限3600秒を設定。監視の10試験とCTest197件の登録・排他・総時限を確認し、各ケース進捗停止180秒は維持。旧時間超過の証拠を残し、新しい固定ソース・設定で全体・配布版を最初から検証する。完成配布版の判定は待ち）。過去の記録: 限定所有は終了(Codex、2026-11-09。V2SelfTestUiReplay.cppの既存Popup入力補助とサブメニュー回帰だけ。関連UI6件・実UI422の114部品整理/STEP/再読込が成功。Windows全体・配布版ゲートは待ち。製品UI・幾何・公開API・保存形式は対象外)。従来の全体担当記録: 進行中(Claude。ER1/ER2 の受入モデル、図つきマニュアル、見本 .kcd2、文書を開く道、配布 script は完了。実機での配布zip確認と切替が残り) | WP-01..11 | 全受入、マニュアル、配布、切替 |
| WP-13 | 保留(オーナー指示待ち。「V2が満足いくものになるまでV1は消すな。満足したら指示する」2026-09-09)。準備だけ進める | WP-12 | 旧実装削除と最終整理 |
| WP-14 | 重点検証済み(Codex、2026-11-04段階2。選択・候補照合索引、非表示測定遅延。UI13経路成功、ホバー中央値7.07→0.75 ms。全体検証は後段) | WP-08 | 統合UI/UX、選択、カーソル、スナップ、ToolSession、プロパティ、プレビュー、画面復元 |

状態は `未着手 / 進行中(担当、branch、date) / blocked(理由、試行) / 完了(commit、試験)` のいずれか。
担当開始時と完了時は、この表だけを変更する独立コミットを先にpushする。

## 2. 共通Definition of Done

各WPは次を全て満たすまで完了にしない。

1. 規範文書に対応する実装がある。
2. 対応する受入試験またはそのWPで実行可能な下位試験がある。
3. successだけでなくinvalid/degenerate/cancel/retryを試験する。
4. public APIに表示名参照、Qt型、OCCT型が漏れていない。
5. 例外でアプリまたはtest runner全体が落ちない。
6. 変更した全ファイルをformatし、警告0でbuildする。
7. `scripts/check-v2.ps1` の実行可能範囲が通る。
8. Windows/Qt/OCCT変更はWindows実機またはCIで通る。
9. 仕様との差分が0、または採用済みADRで説明されている。
10. 作業ブランチをpushし、commit hash、試験、未実施項目を報告する。

「後で接続する空ボタン」「常に固定値を返す仮実装」「見た目だけのmesh」「TODOで逃がした必須処理」は
成果物として数えない。

## 3. コーディング規則

### 3.1 新規コードの大きさ

- 新規 `.cpp` は原則1500行以下。
- 新規 public headerは500行以下。
- V2のMainWindow shellは400行以下。
- 1関数100行超は分割する。幾何アルゴリズムで必要な場合は関数冒頭に理由を1行記す。
- `Utils.cpp`、`Helpers.cpp` のような責務不明ファイルを作らない。
- 同じ分岐または変換を3回書かない。
- UI toolは共通 `ToolController` state machineへ登録し、巨大enum比較を増やさない。

### 3.2 禁止

- 表示名でEntityを検索して依存参照する。
- UIクラス内で幾何計算する。
- core public APIへQString/QColor/QPoint/TopoDS_Shapeを入れる。
- preview meshをPartの正本にする。
- 最寄り要素へ壊れた参照を自動付け替えする。
- `catch (...) { return success; }`。
- invalid inputに空Entityを返す。
- 失敗したFeatureの一部outputだけをDocumentへ残す。
- テストを通すために許容差をその場で拡大する。
- unordered containerの順序を保存結果、自動候補順、番号へ使う。
- 仕様外の機能を「ついで」に追加する。
- 他WPが所有するpublic headerを相談なしに変更する。
- 旧実装へV2分岐を追加して一時的な二重経路を恒久化する。

### 3.3 必須

- エラーcodeを安定させ、日本語文とは分離する。
- 許容差を `GeometryTolerance` から受け取る。
- ID generator、clock、filesystem failure、cancelをtestで注入可能にする。
- public API変更にはcompile testまたは直接unit testを付ける。
- expensive operationはCancellationTokenを確認する。
- source revisionとresult revisionを照合する。
- test fixtureへ実数値と由来を記す。
- 1コミット1目的。機械的移動と挙動変更を分ける。

## 4. WP-00 規範文書

### Deliverables

- `docs/v2/README.md`
- `docs/v2/product-contract.md`
- `docs/v2/architecture-and-data.md`
- `docs/v2/public-api-contract.md`
- `docs/v2/kcd2-format.md`
- `docs/v2/geometry-contract.md`
- `docs/v2/fabrication-contract.md`
- `docs/v2/ui-workflows.md`
- `docs/v2/command-catalog.md`
- `docs/v2/acceptance-tests.md`
- `docs/v2/traceability-matrix.md`
- `docs/v2/implementation-work-packages.md`
- `docs/v2/agent-master-prompt.md`
- `docs/v2/integration-lead-prompt.md`
- ADR 0026
- `AGENTS.md` と `CLAUDE.md` からV2入口へのリンク

### 完了確認

- 用語検索で利用者向け `Surface/Plate/Body` の扱いが矛盾しない。
- 全PRD必須領域にAT試験がある。
- WP依存にcycleがない。
- 旧文書よりV2が優先されることが明記される。
- オーナー未確認の重大分岐が残っていない。

## 5. WP-01 Build scaffold

### 所有

- root `CMakeLists.txt`
- 依存取得方法の決定(ADR 0027。`vcpkg.json` は追加しない — 理由はADR参照)
- `scripts/check-v2.ps1`, `scripts/check-v2.sh`
- `.github/workflows/windows-build.yml`(V2ブランチでCIを回し、`kachakacha_cad_next.exe` を配布zipへ入れる)
- V2 targetだけの空でない最小source
- V2試験の土台(`src/next/kachakacha/base/TestHarness.h`。1件失敗で残りを止めない)
- `docs/licensing-audit.md`

### 実装

- `kachakacha_v2_core`、`kachakacha_v2_occt`、`kachakacha_cad_next` を追加。
- 現行targetとtestを壊さない。
- 依存の取り方をADR 0027で決める。`vcpkg.json` を置くとvcpkgがマニフェストモードへ
  切り替わり、Qt/OCCTの解決が壊れるため、初回は追加しない。
- test-only以外の新依存を追加しない。
- `check-v2` はconfigure/build/ctestを行い、test未登録なら失敗する。

### Gate(一次)

- 現行 `check.ps1`。
- `check-v2.ps1`。
- `AT-ARC-001` 依存境界(V2 coreがQt/OCCTをincludeしない)。
- `AT-ARC-005` コード衛生(ファイル1500行・関数100行・未完了マーカー)。
- 試験土台が「1件失敗で残りを停止しない」ことを、土台自身の試験で示す。
- ライセンス表更新。
- next exeが空ウィンドウではなく、versionと「V2準備中」を出す最小shell。これは製品機能完成には数えない。

## 6. WP-02 Foundation

### 所有

- `base/Ids.*`
- `base/Diagnostic.*`
- `geometry/GeometryTolerance.*`
- `geometry/Units.*`
- `geometry/Vector*` の移植/整理
- test ID generator

### API

- strong UUID wrappers。
- parse/format/order/hash。
- Diagnostic value types。
- finite number validation。
- document unit conversion。
- global default tolerance factory。

### Gate

- UUID roundtrip、invalid parse、fixed generator、stable ordering。
- unit dimensional mismatch。
- tolerance model diagonal boundary。
- NaN/Infinity rejection。

## 7. WP-03 Document/DAG/Command

### 所有

- `domain/Entity.*`
- `domain/Feature.*`
- `domain/FabricationSettings.*`
- `document/Document.*`
- `document/FeatureGraph.*`
- `document/DocumentCommand.*`
- `document/UndoStack.*`
- `document/Group.*`

### API契約

- Entity/Featureのadd/update/removeはCommandだけ。
- typed refsとBrokenReference。
- DAG validation、affected subgraph、revision。
- transaction candidate/commit/rollback。
- active groupとderived group。
- immutable `DocumentSnapshot`。

### Gate

- AT-DOC-001から005。
- 100回Undo/Redo。
- randomized DAG property test。seed固定、cycle拒否、順序決定性。

## 8. WP-04 Wire/Chain

### 所有

- `geometry/CurveSegment.*`
- `geometry/Wire3d.*`
- `geometry/WireChain.*`
- `geometry/Intersections.*`
- `modeling/WireCommands.*`
- `io/NumericExpression.*` の移植

### 実装順

1. 値型とevaluation。
2. arc length/closest/split。
3. endpoint graph。
4. deterministic chain。
5. intersection。
6. trim/extend。
7. join/G1/G2。
8. arc constructors。
9. expression。

### Gate

- AT-WIR-001から008。
- 既存Wire testsの同等ケースを移植。
- Polyline化による正本変換0件。
- branch/gap/degenerateのcode固定。

## 9. WP-05 `.kcd2`

### 所有

- `io/KcdArchive.*`
- `io/DocumentJson.*`
- `io/SchemaV2.*`
- save/open tests

### 実装

- ZIP container。
- `document.json`。
- frozen/imported BREP asset index。
- canonical JSON writer。配列表示順は維持、object keyは安定順。
- atomic save、reopen validation、backup。
- old format detection。

### Gate

- AT-EXP-001から004。
- failure injection各段階。
- zip-slip pathを拒否。
- 1GB超、異常圧縮率、重複entryに上限と拒否。
- JSON recursion depthと配列件数に安全上限。

## 10. WP-06 OCCT/GuideSurface

### 所有

- `kernel/OcctGeometryEvaluator.*`
- `kernel/OcctCurveConversion.*`
- `kernel/OcctGuideSurface.*`
- `modeling/GuideSurfaceFeature.*`
- kernel cache

### 実装

- core曲線とOCCT edge/wireの双方向変換。
- Planar/Ruled/Loft/Guided/Gordon/BoundaryFill/OffsetGuide。
- input curve deviation validation。
- cancellation checkpoints。
- cache key = document revision + feature revision + tolerance。
- TopoDS objectをcoreへ返さない。

### Gate

- AT-GEO-001から007。
- invalid inputsでOCCT例外をDiagnostic化。
- 同じ入力のSubshapeKey順が同じ。
- leak/handle lifetime smoke。

## 11. WP-07 Part/Extrude/Boolean

2026-11-08限定所有（分割の別件）: 進行中（Codex）。更新8の実UI186で、結合済みの曲面部品を
Z27.15の平面で分割すると両側の体積和が一致せず下見を拒否された。`OcctShellSplit.cpp`の
私有分割と対応回帰だけを担当する。入力・両側の幾何と体積和、閉鎖性、精度、公開API、保存形式を維持し、
同じ実UI経路の保存/履歴/再読込/STEPと、非接触・穴・回転・複数領域を確認する。
下記の更新8の結合性能修正の限定所有は完了のままであり、同時に他WPへ着手しない。
分割の同じ検証で、STEP再読込のUV外接領域が切取られた実形状より大きくなり誤拒否する経路も確認した。
必要な私有ノット分割補助と`OcctOutput.cpp`内の再読込範囲照合を限定範囲へ含める。
nativeの切取られた形状から範囲を計測し、既存閾値と出力内容・公開APIは維持する。WP-11全体の所有は変えない。

2026-11-08限定所有: 完了（Codex、fda71933bの更新8で全体・配布版検証と公開を完了）。更新7の実UI181で、添付由来の隣接する曲面ソリッド2個の
「足す」が180秒上限に達した。既存Booleanの私有計算の段階計時、限定した高速化と回帰だけを担当する。
入力・結果の幾何、閉鎖性・体積・自己交差・連結性の検査、精度・時間上限、公開APIと保存形式は維持する。
同じUI経路と保存/履歴/再読込/STEP、接触・非接触・重複・回転・複数工具で確認する。
段階計測で結合と結果整理は計約2秒、呼出先の立体検査が診断60秒上限へ達した。
PartValidation相当の検査を置くOcctSolidExport.cppの私有解析分割とOcctIntersectionPartition.cppも
限定所有へ含む。出力API・出力内容・安全判定は維持し、出力機能全体の所有は変更しない。
WP-10の限定所有は完了し、他WPへ同時着手しない。従来の進捗記録と未完了項目は保全する。
既存ノットでの解析分割を先に試し、同じ体積・外形・閉鎖性・自己交差の基準で採否を判断する。
入力のnative回帰2例、実UI181/184b/185、CTest197/197、UI713/713×開発・配布、通常起動、
従来版自己診断と公開ZIPのリモート照合が成功した。この私有性能修正だけを完了とし、WP-07全体の完了判定は変えない。

### 所有

- `modeling/PartFeature.*`
- `modeling/ExtrudeFeature.*`
- `modeling/BooleanFeature.*`
- `kernel/OcctPartBuilder.*`
- `kernel/SubshapeNaming.*`
- `kernel/PartValidation.*`

### 実装順

1. profile faceとholes。
2. basic extrude。
3. semantic subshape naming。
4. wire cage planar shell。
5. GuideSurface trim patches。
6. shell sew/solid validation。
7. ToTarget。
8. add/cut。
9. disconnected result preview。

### Gate

- AT-GEO-010から013。
- AT-EXT-001から008。
- BRepCheck valid、volume、connectedness。
- invalid shapeをDocumentへcommitしない。
- STL/STEPはWP-11まで仮出力しない。

## 12. WP-08 Qt shell/作図/View

### 所有

- `src/apps/cad_next/` のshell、viewport、selection、tool controller、作図panel、測定window、theme。
- core変更は禁止。必要APIは統合担当へ依頼する。

### 構成

```text
MainShell
ModeBar
ModelTree
PropertyPanelHost
OperationGuide
ViewportWidget
SelectionController
SnapController
ViewController
ToolControllerRegistry
CursorNumericInput
DrawingPanel
MeasurementWindow
DisplaySettings
Win95Theme
```

各toolは `IToolController` を実装し、mouse/key eventを巨大switchへ集約しない。

### Gate

- AT-UIX-001から006、008から011の作図部分。
- AT-MEA-001から005のUI表示と作図点作成。
- `command-catalog.md` 8章の完全性ゲート。
- 100/125/150/200%DPI画像。
- View cube quaternion test。
- Shift snap suppression。
- app起動と通常終了。

## 13. WP-09 Fabrication core

### 所有

- `fabrication/SurfaceAnalysis.*`
- `fabrication/PanelCandidate.*`
- `fabrication/PanelOptimizer.*`
- `fabrication/ReliefCut.*`
- `fabrication/OpeningMapping.*`
- `fabrication/Develop.*`
- `fabrication/AssemblySolver.*`
- `fabrication/FoldState.*`
- `kernel/OcctFabricationGeometryProvider.*`

### 実装順

1. Planar/Cylindrical/Conical解析解。
2. B-Rep cacheからpure fabrication inputを作るprovider。
3. panel metrics。
4. deterministic candidate generation。
5. lexicographic optimizer。
6. manual roles。
7. opening clipping/junction。
8. Straight/V/CurvedV。
9. pattern mapping。
10. hinge/developable assembly。
11. closed loop solver。
12. arbitrary state Wire/Part request。

### Gate

- AT-FAB-001から012、014。
- AT-ARC-006。
- 各候補の数値metrics。
- 0/30/100%寸法不変。
- triangle interpolation実装が存在しないことをreview。
- ER1 fixtureを実行可能なところまで用意。最終判定はWP-12。

## 14. WP-10 Model/Fabrication UI

2026-11-09出力下見の限定所有: 重点検証済み（Codex、出力UI24件、実UI454/456と2部品のnative照合が成功。限定所有は終了、全体・配布版ゲート待ち）。実UI450/454の値変更ごと約4.8秒の遅延を対象に、Output selection shellの私有下見・確定接続と回帰だけを担当する。下見は取り込んだ独立形状の表示を剛体変換し、保存/コピー/合成の前には現在の配置に対応する実形状を従来どおり生成・検査する。公開kernel API・保存形式・最終検査・他WPの所有を変えない。受入はrefactoring-plan参照。

2026-11-09再限定所有: 重点検証済み（Codex、関連製作UI12件・平面投影UI3件・出力UI24件、実UI453の2工程。限定所有は終了、全体・配布版ゲート待ち）。細い平面曲線の対応が元の4曲線を数千の微小直線へ置き換えて固定生成を妨げる実UI447 P091/P093を対象とし、既存V2PlanarCurvesの私有対応と回帰だけを担当する。元曲線/原寸/板厚・許容値・公開API・保存形式を保持し、微小辺の削除やkernel閾値緩和をしない。診断と受入はrefactoring-plan参照。他WPへ同時着手しない。

2026-11-09限定所有: 重点検証済み（Codex、関連CTest10群・製作UI11件・出力UI24件・実UI446/448。限定所有は終了し、全体・配布版ゲート待ち）。組立0%の固定生成で3036面となった実UI445を対象に、既存の私有材料面組立とnative境界構築補助だけを限定所有する。平面性が証明できる支持面を一枚とし、同じ頂点/全線分を保持する次数1 native境界へまとめる。公開API・保存形式・近似/展開定義・誤差予算を変えず、既存穴検査と非平面/折れの経路を維持する。受入と証拠はrefactoring-plan参照。他WPの状態/所有は変更しない。

2026-11-08限定所有: 全体・配布版検証済み（Codex、29879051fの更新7を公開済み）。Output selection UI shellの既存独立出力だけを拡張し、
選択した形状を別の既存KCD2とまとめて別名保存できるようにする。元の両ファイル・履歴・参照・資産を保ち、
新しいUUIDで追加する。対象の取消/不正/変更後の古い読込と原本上書きを拒否する。
公開コアAPI・保存形式・幾何serviceと他WPは変更しない。従来の所有・検証記録は保持する。
事前9件、CTest197件（skipなし）、開発/配布UI各713件、通常Windows起動と従来自己試験が成功。
実UI168/170の既存68部品への追加、元71定義の保持、動作中の読込取消と再選択も成功した。
正式publish後にGitHubの対象・タグ・最新タグ・ZIPサイズとSHA256を照合した。この限定所有は完了。

### 所有

- Part mode panel/controllers。
- GuideSurface role table。
- Fabrication panel/controllers。
- Pattern view。
- Output selection UI shell。

### Gate

- AT-UIX-002、007、009。
- 初心者シナリオ1から7を自動操作。
- operation guide全コマンド。
- invalid previewから修正して同じcommandを再実行可能。
- 部材選択と3D highlightの一致。

## 15. WP-11 出力統合

### 所有

- `kernel/PartExport.*`
- `io/PatternSvg.*`
- `io/PatternDxf.*`
- Qt PDF adapter
- output validation/controller

### 実装

- 同一B-RepからSTEP/STL。
- arbitrary fold state。
- selected Parts/Panels。
- SVG/DXF native curves。
- 1:1 tiled PDF。
- temp write/validate/replace。

### Gate

- AT-EXP-010から013。
- AT-FAB-011、012、014。
- 出力物を別readerで再読込検査。
- 0byte/partial fileを残さない。

## 16. WP-12 全受入と切替準備

### 所有

- cross-package testだけ。
- V2 manual。
- sample `.kcd2`。
- screenshot automation。
- distribution packaging。
- CI workflowのV2 gate。

### Gate

- `acceptance-tests.md` 全項目。
- AT-FAB-013 ER1/ER2。
- 画像付き全機能manual。
- 配布zipから起動。
- 実際にexeを起動してsampleを開き、30% STEPとPDFを作る。
- blocker 0。warningは一覧と理由をownerへ提示。

このWPでは必須機能を新規実装しない。欠損が見つかったら所有WPへ戻す。

## 17. WP-13 旧実装削除

### 前提

- **オーナーの明示の指示。** 2026-09-09 に「V2が満足いくものになるまでV1は消すな。
  満足したら指示する」と指示があった。指示が出るまで、削除は1行も行わない。
  準備(棚卸し・移植・手順の確認)だけを進める。
- WP-12完了。
- ownerがV2画面を比較確認。
- CI green。
- release branch/tag方針確定。

### 削除手順

1. next exeを正式名へ。
2. `.kcd2` 拡張子を同一ZIP+JSON内容の正式 `.kcd` へ切り替える。
3. 旧Project/ProjectScript専用経路を削除。
4. Surface/Plate/Body利用者UIを削除。
5. 旧PartModel/FlatPatternの重複経路を削除。
6. 旧sample/testをV2へ移植または削除。
7. CMake targetとscriptを整理。
8. docsの旧仕様に `V2で置換` bannerを追加。
9. `rg` で旧type名、always-false stub、名前参照を検査。
10. full check、self-test、配布zip、実起動。
11. mainへmerge。

旧削除とV2機能追加を同一commitにしない。

## 18. WP-14 UI/UX統合改訂

### 所有

- `docs/v2/ui-ux-integrated-spec.md` と関連UI規範。
- `src/next/kachakacha/app` のSelectionRef、ToolSession、UI意味状態。Qt/OCCTは入れない。
- `src/apps/cad_next` の画面骨格、カーソル、マウス、右コンテキストプロパティ、各ツールadapter。
- `tests_v2` のUIX試験と `cad_next --self-test` のUI操作ケース。

WP-10が所有する製作、曲げ、出力の幾何serviceとDocumentCommandは変更しない。
WP-14はそれらを共通ToolSessionへ接続するUI adapterだけを所有する。公開契約の変更は
ADR 0028、`public-api-contract.md`、compile testを先に更新する。

### 実装順

1. Phase 0: 規範、ADR、受入試験、追跡表、未達台帳、引継ぎ書。
2. Phase 1: sub-element選択、意味状態、cursor/mouse/snap、ToolSession。
3. Phase 2: 固定4モードと重複棚を統合shellへ置換、context properties、DPI/復元。
4. Phase 3: 作図、編集、測定、形状ガイド、部品、製作用近似、出力を順に移行。
5. Phase 4: ER1/初期ER2 1/87の実用操作と画像付きmanual。

### Gate

- AT-UIX-001から013。
- 既存のAT-WIR、AT-WPL、AT-GEO、AT-EXT、AT-FAB、AT-EXPを退行させない。
- `scripts/check-v2.ps1` と `kachakacha_cad_next.exe --self-test`。
- 100/125/150/200% DPIと1366x768/1920x1080の画像確認。
- UIに `板材` 種別/モード/作成コマンド、空の将来機能、固定4モードを残さない。
- WorkPlane切替/削除後もWireのUUID、SegmentId、3D座標を保持する。

### 分割とpush

Phaseごとに独立コミットとし、Phase 1以降はSelection、ToolSession、shell、個別機能群をさらに分ける。
作業ブランチの中間コミットは対応する重点検証を通してpushする。完成候補は必須の
全体ゲートと配布版自己試験を通す。重点検証を全体検証済みと表示しない。
正式な入口と証拠の扱いは `docs/development/verification-workflow.md`。途中状態は
`docs/v2/handover-ui-ux-2026-09-12.md` へ反映する。

## 19. 複数AIの統合規則

### 19.1 統合担当

1人だけが次を所有する。

- この進捗表。
- root CMake/vcpkgの競合解消。
- public contract headerの最終承認。
- cross-WP API変更。
- merge順とrelease branch。

### 19.2 作業担当

- 最新integration branchから `codex/v2-<wp>-<short-name>` を作る。
- 開始ロックを先にpushする。
- 所有ファイル外を変更しない。
- 他WP APIが必要なら、必要signature、理由、試験を統合担当へ提出する。
- 他担当の未完成コードをcopyして独自版を作らない。
- 作業終了時にbranchをpushする。
- merge後に自分のbranch上だけで続けない。最新integrationへ追従する。

### 19.3 競合予防

- 公開headerは所有WPだけが編集する。
- root CMakeへ各担当が直接sourceを追記せず、WP別 `sources.cmake` をincludeする。
- Diagnostic code registryを1ファイルに集約し、重複をtestする。
- test fixture UUID registryを1ファイルに集約する。
- UI文言はtranslation/catalogへ集約し、同じ操作名を各panelへ直書きしない。
- tolerance、unit、ID、selection ref、output targetを独自定義しない。
- 一時adapterには `V2_MIGRATION_ONLY` と削除WPをコメントし、WP-13 testで残存を検出する。

## 20. 引継ぎ報告形式

```text
WP:
branch:
base commit:
commits:

実装した契約ID:
変更した公開API:
変更ファイル:
追加試験:
実行結果:
Windows/CI:
画面確認:
既知の未完:
仕様との差分:
次担当が必要な情報:
```

`既知の未完: なし` と書けない場合、WP状態を完了にしない。
