# リファクタリング Backlog

この文書は、現在の実装を観察して整理した構造改善候補です。各項目は独立した Backlog チケットとして起票し、原則として 1 項目 1 PR で扱います。公開 YAML / JSON スキーマ、ユーザーに見える挙動、既存の CMake ターゲットは変更しません。

## 共通の進め方

- 変更前に現在の振る舞いを固定するテストを追加し、構造変更と仕様変更を同じ PR に混ぜない。
- 移動したコードの責務がテスト可能になった場合だけ、一時ファイルや UI に依存しない単体テストを追加する。
- 既存の `core` / `full` / `builder` プリセットで構成・ビルド・テストし、対象に応じてフロントエンドの `npm test` も実行する。
- 例外メッセージ、YAML / JSON のキー、既定値、ログのイベント名は、意図して変更する項目がない限り維持する。

## Backlog チケットの初期値

各節を独立したチケットとして起票します。タイトルは `REFACTOR-XX` で始まる見出し、状態は `Backlog`、ラベルは `refactor` を初期値とします。優先度は、実行時挙動へ影響する不具合の修正ではなく保守性の改善であるため、すべて `Medium` とします。

| チケット | 対象 | 主な依存 |
| --- | --- | --- |
| `REFACTOR-01` | Scenario Editor のコマンド処理 | なし |
| `REFACTOR-02` | ProfilePage の状態と UI | なし |
| `REFACTOR-03` | Profile / Settings の JSON codec | なし |
| `REFACTOR-04` | Scenario Builder の WebView ホスト | なし |
| `REFACTOR-05` | Detector の実装分割 | なし |
| `REFACTOR-06` | History plot のモデルと描画 | なし |

## REFACTOR-01 Scenario Editor のコマンド処理を機能単位に分割する

### 現状

`libs/scenario-editor/src/commands.cpp` は約 1,600 行あり、パス解決、共有定義の探索、パラメーター置換、ルール編集、定義の作成・削除が同じ匿名名前空間と `detail::mutate_document()` の長い分岐に集中しています。`tests/scenario-editor/scenario_editor_tests.cpp` も約 1,900 行の単一ファイルで、変更の影響範囲をテスト名から追いにくくなっています。

### 変更案

- コマンド名とハンドラーを明示的なレジストリで対応付け、未知のコマンドは従来どおり `ScenarioEditorError` にする。
- `commands.cpp` は公開 API とディスパッチだけにし、値・設定、ルール、共有定義、パラメーターの処理を `commands/` 配下へ分ける。
- 条件と Detector で重複している探索・参照置換・定義検索を、`DefinitionKind` を軸にした共通ヘルパーへ寄せる。
- JSON コマンドの形式や `apply_editor_command()` の原子的な undo/redo 保証は変えない。
- テストをコマンド系統ごとのソースに分割し、同じテスト実行ファイルから実行する。

### 受入条件

- 既存の全シナリオエディターテストが変更なしで通る。
- 各ハンドラーが 1 つの機能領域だけを扱い、新しいコマンド追加時に巨大な分岐を編集する必要がない。
- 失敗したコマンドがドキュメントと undo/redo 履歴を変更しない既存保証を維持する。
- `DIVERGENCESPLITTER_BUILD_SCENARIO_BUILDER=ON` でもビルドできる。

### 検証

```powershell
cmake --preset builder -DCMAKE_BUILD_TYPE=Debug
cmake --build --preset builder --parallel
ctest --preset builder -R "ScenarioEditor|ScenarioV2|ScenarioWorkspace"
```

## REFACTOR-02 ProfilePage を状態・検証・プレビュー・描画に分離する

### 現状

`apps/divergencesplitter/src/ui/profile_page.cpp` は約 950 行で、プロファイルの下書き更新、カメラ / NDI の非同期探索、プレビュー生成、ファイルダイアログ、ImGui 描画、適用前検証を同じクラスが担当しています。検証ロジックが描画コードの中にあり、UI を起動せずに失敗条件を試せません。

### 変更案

- プロファイル適用前の検証を純粋な関数または小さな `ProfileDraftValidator` に移し、シナリオ読み込み関数を差し替え可能にする。
- カメラ一覧・カメラモード・NDI 探索結果とワーカー状態を `SourceDiscoveryState` のような UI 非依存の状態へ分離する。
- `ProfilePage` は入力イベントと ImGui 描画に集中し、プレビューの開始・停止と、ソース変更または再トグルによる再試行の扱いは専用のコントローラーへ移す。
- ソース種別ごとの描画関数は残してよいが、プロファイルの値変更と描画を同じ関数で行わない。

### 受入条件

- 空の入力、相対パス、不正ポート、存在しないシナリオ、Python シナリオ拒否の挙動が変わらない。
- 不正な下書きを適用してもセッションと保存済みプロファイルが変化しない。
- 偽のシナリオローダーと探索関数を使って、UI なしで主要な検証・状態遷移をテストできる。
- プレビューの入力失敗後は、ソースを編集するか Preview input を再トグルしたときだけ再試行し、自動では再オープンしない。タブ非表示時の停止とセッション開始時の一時停止は従来どおり動く。

### 検証

```powershell
cmake --preset full
cmake --build --preset full --parallel
ctest --preset full
```

## REFACTOR-03 Profile / Settings の JSON codec をファイル I/O から分離する

### 現状

`libs/runtime/src/configuration.cpp` は約 500 行で、JSON の読み書き、厳密なキー検証、v1 から v2 への移行、ソース設定の変換、アプリケーションデータのパス決定、タイムスタンプ生成を同じ翻訳単位に持っています。テストは一時ファイル経由が中心で、codec 単体の境界が明確ではありません。

### 変更案

- `nlohmann::json` と `Profile` / `AppSettings` を相互変換する codec を分離し、文字列または JSON 値を入力にできるようにする。
- 古いプロファイルの移行処理を codec から分け、入力バージョンごとの変換としてテストする。
- `application_data_directory()`、既定パス、`current_timestamp()` など OS / 環境依存の処理を別モジュールへ移す。
- 公開 API の `load_profile()` / `save_profile()` / `load_app_settings()` / `save_app_settings()` は薄いファイル I/O ラッパーとして残す。

### 受入条件

- v2 の保存・読み込み、v1 のポート移行、UTF-8 パス、変換設定の round-trip が従来どおり通る。
- 未知のフィールド、欠落フィールド、型不正、相対パス、範囲外ポートのエラー種別とメッセージが変わらない。
- codec のテストが一時ディレクトリを作らずに主要ケースを検証できる。
- Windows と非 Windows の既定パス分岐を個別に確認できる。

### 検証

```powershell
cmake --preset core
cmake --build --preset core --parallel
ctest --preset core -R "Profile|AppSettings|Configuration"
```

## REFACTOR-04 Scenario Builder の WebView ホストを責務別に分割する

### 現状

`apps/scenario-builder/native/webview_host.cpp` は約 850 行で、Win32 ウィンドウ、WebView2 の初期化・イベント登録、JSON メッセージの解釈、エディターセッション、ワークスペース、ファイルダイアログ、画像の data URL 化を 1 クラスで扱っています。ブリッジ処理のテストには WebView2 とウィンドウが必要です。

### 変更案

- WebView のメッセージ JSON を受けて結果 JSON を返すブリッジ層を、HWND と WebView2 から独立させる。
- セッション / ワークスペース操作を `ScenarioBuilderApplication` にまとめ、ファイル選択はコールバックまたは小さなダイアログインターフェースとして注入する。
- `WebViewHost` は COM・Win32 ウィンドウ・WebView2 のライフサイクルとブリッジ層の接続に限定する。
- 画像の読み込みと base64 変換はファイルダイアログから分け、失敗時の JSON エラー形式をテスト可能にする。

### 受入条件

- 既存の WebView ブリッジメッセージ名、返却 JSON、エラー時の表示が変わらない。
- open / save / import asset / command の主要経路を、WebView2 を起動せずに偽ダイアログでテストできる。
- 未保存変更の確認、ウィンドウ終了、smoke test の終了コードが従来どおり動く。
- Scenario Builder の単体テスト、フロントエンドテスト、Windows スモークテストが通る。

### 検証

```powershell
cmake --preset builder -DCMAKE_BUILD_TYPE=Release
cmake --build --preset builder --parallel
ctest --preset builder -R "ScenarioEditor|ScenarioV2|ScenarioWorkspace"
Push-Location apps/scenario-builder/frontend
npm test
Pop-Location
$dist = "build/scenario-builder-dist"
Remove-Item -Recurse -Force $dist -ErrorAction SilentlyContinue
cmake --install build/builder --prefix $dist --component ScenarioBuilder
Compress-Archive -Path "$dist/*" -DestinationPath "build/ScenarioBuilder-windows-x64.zip" -Force
python tools/verify_windows_zip.py --archive build/ScenarioBuilder-windows-x64.zip --scenario-builder-only
```

最後のコマンドは CI の `Verify extracted Scenario Builder ZIP` ステップ（`.github/workflows/scenario-builder.yml`）と同じで、ZIP を展開して `ScenarioBuilder.exe` を起動する Windows スモークテストです。

## REFACTOR-05 Detector 実装を種類別に分割し、画像処理共通部を整理する

### 現状

`libs/core/src/detectors.cpp` は約 800 行で、ROI 処理、BGR8 検証、RMS の 8-bit 最適化、ハッシュ計算、参照画像の準備、各 Detector の `detect()` / `describe()` / `cache_key()` が 1 ファイルにあります。Detector を追加・修正するたびに共通ヘルパーと他の実装のコンテキストを同時に読む必要があります。

### 変更案

- ROI、フレーム変換、BGR8 検証、キャッシュキー生成、RMS の 8-bit 比較を `detectors/common` に移す。
- Template Match、平均絶対差 / RMS / ヒストグラム / 知覚ハッシュ / 差分ハッシュ / 平均輝度 / 色範囲 / 位相相関を、実装ファミリーごとの翻訳単位に分ける。
- `detect()` のキャッシュ入口と `describe()` の文字列形式は共通化し、アルゴリズム固有の処理だけを各ファイルに残す。
- 公開ヘッダーと Detector の生成方法は変えない。

### 受入条件

- Detector、frame cache、recorded pipeline の既存テストが通る。
- `type_name()`、`cache_key()`、`describe()` の出力が同一入力で変わらない。
- 8-bit 参照画像を使う RMS の高速経路と、非 8-bit フレームとの互換経路が維持される。
- Detector ごとのテストを追加・移動しても、CTest の登録数と実行時間が意図せず大きく増えない。

### 検証

```powershell
cmake --preset core-release
cmake --build --preset core-release --parallel
ctest --preset core-release -R "Detector|FrameCache|RecordedPipeline|recorded_pipeline_repeat"
```

## REFACTOR-06 History plot のデータ生成と描画・操作を分離する

### 現状

`apps/divergencesplitter/src/ui/history_plot.cpp` は約 650 行で、評価履歴スナップショットからの系列・マーカー・保持区間の生成、共有履歴の色決定、ImDrawList メッシュのキャプチャ、ImPlot の描画、クリック・ズーム操作が同じファイルにあります。表示ロジックの変更とデータ解釈の変更を分けて検証しにくい構成です。

### 変更案

- スナップショットから `HistoryPlotModel`（系列、マーカー、保持区間、共有チャートの入力）を作る純粋な投影処理を抽出する。
- ImPlot / ImDrawList を使う描画と操作を renderer に移し、モデル生成は ImGui に依存させない。
- 色の選択とコントラスト補正は、テスト可能な純粋関数として renderer から切り出す。
- 既存のクリック結果とモックデータの見た目を変えない。

### 受入条件

- 既存の `history_plot_tests` が通り、同じスナップショットから同じ系列・マーカー・クリック結果が得られる。
- データ生成のテストが ImGui コンテキストなしで実行できる。
- 共有履歴と単一条件の両方で、表示範囲、保持マーカー、クリック判定が従来どおり動く。
- 描画コードの移動後も full ビルドと UI テストが通る。

### 検証

```powershell
cmake --preset full
cmake --build --preset full --parallel
ctest --preset full -R "^(HistoryPlot|MonitorModel|ProfileDocument|ProfilePreview|ProfileSourceSwitching|NdiDiscoveryWorker|ImGuiLabels|Text)\."
```

## 今回はチケット化しない候補

- `InstanceRuntime` の接続ループとアクション確認状態の分割は価値があるが、スレッド境界と再接続の仕様を先に characterization test で固定する必要がある。
- `ScenarioRuntime` の状態機械の分割は、LiveSplit.Bridge の遷移タイミングを確認してから行う。
- YAML スキーマ知識のコア / エディター / フロントエンド間の共通化は、互換性への影響が大きいため、上記の分割が完了した後に別途設計する。
