# ue-otel

Unreal Engine 5.8 から OpenTelemetry のトレース・メトリクス・ログを送り、手元の Grafana で見るためのサンプルです。

UE のプラグイン「OtelLite」が、UE に最初から入っている HTTP と JSON の機能で、OTLP/HTTP（JSON）を送ります。受け取る側は grafana/otel-lgtm です。

## 必要なもの

- Windows 11
- Docker Desktop
- Unreal Engine 5.8（Epic Games Launcher から入れる）
- Visual Studio 2022（C++ のデスクトップ開発とゲーム開発のワークロード）

Visual Studio 2022 は次のコマンドで入れられます。

```powershell
winget install --id Microsoft.VisualStudio.2022.Community -e --source winget --override "--passive --wait --norestart --add Microsoft.VisualStudio.Workload.NativeDesktop --add Microsoft.VisualStudio.Workload.NativeGame --add Microsoft.VisualStudio.Workload.ManagedDesktop --includeRecommended"
```

## 1. 受け取る側を起動する

```powershell
docker compose -f observability/compose.yaml up -d
```

Grafana は http://localhost:3000 で開けます。OtelLite は `http://127.0.0.1:4318` に送ります。

UE を使わずに届くかを確かめるときは、疎通テストのスクリプトを実行します。3 つとも `OK ... -> 200` と出れば届いています。

```powershell
powershell -ExecutionPolicy Bypass -File scripts\Send-OtlpSmokeTest.ps1
```

止めるときは次のコマンドです。送ったデータも消えます。

```powershell
docker compose -f observability/compose.yaml down
```

## 2. UE のプロジェクトを用意する

OtelSandbox/ には、.uproject や Config/ などの設定ファイルだけを入れています。C++ のコードとアセットは、Third Person テンプレートから作って足してください。

1. UE 5.8 で「ゲーム → Third Person → C++」を選び、名前を OtelSandbox にして、このリポジトリの外に作る
2. エディタを閉じ、作ったプロジェクトの Source/ と Content/ を、このリポジトリの OtelSandbox/ にコピーする
3. プラグインをジャンクションでプロジェクトにつなぐ

   ```powershell
   New-Item -ItemType Directory -Force .\OtelSandbox\Plugins
   ```

   ```powershell
   New-Item -ItemType Junction -Path .\OtelSandbox\Plugins\OtelLite -Target (Resolve-Path .\Plugins\OtelLite)
   ```

4. OtelSandbox.uproject をダブルクリックし、「モジュールをリビルドしますか？」で「はい」を押す

コマンドでビルドする場合は次のとおりです。

```powershell
& "C:\Program Files\Epic Games\UE_5.8\Engine\Build\BatchFiles\Build.bat" OtelSandboxEditor Win64 Development -Project="$PWD\OtelSandbox\OtelSandbox.uproject" -WaitMutex
```

エディタの Output Log に `LogOtelLite: OtelLite 0.1.0 enabled` と出ていれば、OtelLite が動いています。

## 3. Grafana で見る

ダッシュボードは http://localhost:3000/d/ue-otel-overview で開けます。FPS・フレーム時間・ヒッチ・メモリ・トレースを 1 画面で見られます。

エディタの下部にあるコンソールでコマンドを打つと、span を送って試せます。Tempo では、右の列の名前で探します。

| 操作 | 送られるもの | Tempo で探す span |
|---|---|---|
| エディタを起動する | 起動にかかった時間 | editor.startup |
| `otel.TestSpan` | 親子の span と、Warning のログ 1 行 | otel.test |
| `otel.SimulateHitch 150 3 5` | ゲームスレッドを 150 ms 止めた区間（5 秒おきに 3 回） | otel.simulated_hitch |
| `open <マップ名>` | マップのロードにかかった時間 | level.load |

otel.TestSpan で送ったログを Loki で開くと、trace_id のリンクから Tempo のトレースへ飛べます。

エディタはウィンドウが前面にないと fps が落ちるので、OtelLite はその間のフレームを記録しません。フレーム時間を測るときは、ゲームとして起動してください。

```powershell
& "C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe" "$PWD\OtelSandbox\OtelSandbox.uproject" -game -windowed -ResX=1280 -ResY=720
```

## 4. 計装を書く

プロジェクトのコードから使うときは、OtelSandbox.Build.cs の PrivateDependencyModuleNames に "OtelLite" を足します。

```cpp
#include "OtelLite.h"

void AMyActor::LoadAssets()
{
	// 関数が終わるまでが 1 つの span になる。中で作った span は、この span の子になる
	OTEL_SCOPED_SPAN(TEXT("assets.load"));
	// ...
}

// フレームをまたぐ処理は、始めたときの FOtelSpan を持っておき、終わったら End() を呼ぶ
FOtelSpan Span = FOtelTracer::StartSpan(TEXT("scene.transition"));
Span.SetStringAttribute(TEXT("scene.name"), TEXT("Main"));
// ...
Span.End();
```

### ほかのサービスのトレースにつなぐ

環境変数 TRACEPARENT か `-OtelTraceParent=<traceparent>` を付けて UE を起動すると、起動の span がその子になります。

実行中に WebSocket や HTTP で受け取った traceparent を親にするときは、次のように書きます。

```cpp
FOtelSpanContext Remote;
if (FOtelSpanContext::TryParseTraceParent(ReceivedTraceParent, Remote))
{
	FOtelSpanOptions Options;
	Options.Kind = EOtelSpanKind::Server;
	Options.Parent = Remote;
	FOtelSpan Span = FOtelTracer::StartSpan(TEXT("remote.request"), Options);

	// UE から外へリクエストするときは、この span の traceparent をヘッダーに付ける
	Request->SetHeader(TEXT("traceparent"), Span.GetContext().ToTraceParent());
}
```

次のスクリプトは、外のサービスの役として UE を起動し、30 秒後に閉じます。表示された traceId を Tempo で開くと、2 つのサービスにまたがるトレースを見られます。

```powershell
powershell -ExecutionPolicy Bypass -File scripts\Start-TracedLaunch.ps1 -Seconds 30
```

## 設定

プロジェクト設定の「Plugins → OtelLite」で変えられます。値は OtelSandbox/Config/DefaultGame.ini に保存されます。

| 設定 | 既定値 | 内容 |
|---|---|---|
| bEnabled | True | OtelLite を動かすかどうか |
| Endpoint | http://127.0.0.1:4318 | 送り先 |
| FlushIntervalSeconds | 5 | span とログを送る間隔（秒） |
| MetricsExportIntervalSeconds | 10 | メトリクスを送る間隔（秒） |
| HitchThresholdMs | 50 | ヒッチとして数えるフレーム時間（ms） |
| LogMinVerbosity | Warning | 送るログの最低レベル |

起動するときに、環境変数かコマンドラインで上書きもできます。両方を指定したときは、コマンドラインが優先されます。

| 変えたいもの | 環境変数 | コマンドライン |
|---|---|---|
| 送り先 | OTEL_EXPORTER_OTLP_ENDPOINT | -OtelEndpoint=&lt;URL&gt; |
| サービス名 | OTEL_SERVICE_NAME | なし |
| OtelLite を止める | OTEL_SDK_DISABLED=true | -NoOtel |

## オーバーヘッドを測る

OtelLite を有効にした場合と無効にした場合を交互に起動し、UE の CSV プロファイラーでフレーム時間を比べます。-Runs は組の数です。

```powershell
powershell -ExecutionPolicy Bypass -File scripts\Measure-Overhead.ps1 -Runs 3
```

### MetaHuman を置いて測る

最初に一度だけ、手で準備します。MetaHuman Creator のプラグインは、OtelSandbox.uproject で有効にしてあります。

1. UE を閉じてから、Epic Games Launcher の「ライブラリ → 5.8 → オプション」で MetaHuman Creator Core Data を追加する（5.75 GB）
2. コンテンツブラウザで右クリックし、「MetaHuman → MetaHuman キャラクター」で /Game/MH_Bench を作って保存する

あとは、MetaHuman の組み立て・計測用のマップの作成・計測の順に、スクリプトを実行します。組み立てでは Epic のクラウドを使うので、初回は Epic のサインイン画面が出ます。

```powershell
powershell -ExecutionPolicy Bypass -File scripts\Build-MetaHuman.ps1 -Character /Game/MH_Bench
```

```powershell
powershell -ExecutionPolicy Bypass -File scripts\New-MetaHumanBench.ps1 -MetaHuman /Game/MetaHumans/MH_Bench -Count 1
```

```powershell
powershell -ExecutionPolicy Bypass -File scripts\Measure-Overhead.ps1 -Map /Game/OtelBench/Lvl_MetaHumanBench -Tag metahuman -Runs 3
```

## テスト

traceparent の読み書きのテストは、次のコマンドで実行します。

```powershell
& "C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "$PWD\OtelSandbox\OtelSandbox.uproject" -ExecCmds="Automation RunTests OtelLite; Quit" -unattended -nullrhi -nosplash -NoOtel
```

## ライセンス

[MIT](LICENSE) です。Epic の Third Person テンプレートのコードとアセットは、このリポジトリに含めていません。
