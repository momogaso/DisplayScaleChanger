# DisplayScaleChanger

ディスプレイのDPIスケール（拡大率）をワンクリックで変更する Windows 用タスクトレイ常駐ユーティリティ。

## 概要

- **対象OS**: Windows 10 / 11 (x64)
- **開発環境**: Visual Studio 2022 (PlatformToolset v145)
- **言語**: C++ (Win32 API), 単一ソースファイル (~780行)
- **DPI対応**: Per-Monitor DPI Aware V2

## 動作

### タスクトレイ常駐

| 操作 | 動作 |
|------|------|
| 起動 | タスクトレイにアイコン表示（ウィンドウは非表示） |
| トレイアイコン **左クリック** | ウィンドウ表示/非表示トグル |
| トレイアイコン **右クリック** | 「Exit」メニューで終了 |
| ウィンドウの **X** / **ESC** | トレイに格納（終了しない） |

### メインウィンドウ

| UI要素 | 動作 |
|--------|------|
| **1, 2, 3...** ボタン (1段目) | 接続中のディスプレイ数に応じて表示。クリックで対象選択（太字） |
| **N** ボタン (1段目右端) | 各ディスプレイ中央に識別番号を **1.5秒間** オーバーレイ表示 |
| **100% 125% 150% 200% 225% 250% 300%** (2段目) | ディスプレイ選択後に表示。現在のスケールは `*` 付きで無効化。クリックで即時変更 |

- モニターが1台の場合、自動的にそのディスプレイが選択される
- ウィンドウは常に最前面（`WS_EX_TOPMOST`）
- ウィンドウ表示時にモニター情報を毎回リフレッシュ

## 技術詳細

### DPIスケール変更API

Windows の非公開 `DisplayConfigGetDeviceInfo` / `DisplayConfigSetDeviceInfo` API を使用。
Windows 設定アプリが内部的に使用しているものと同じ。

```
GET: DISPLAYCONFIG_DEVICE_INFO_TYPE = -3
SET: DISPLAYCONFIG_DEVICE_INFO_TYPE = -4
```

**重要**: GET=-3, SET=-4 の順番を間違えると ERROR_INVALID_PARAMETER (87) が発生する。

### 構造体定義

```cpp
struct DISPLAYCONFIG_GET_DPI {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;  // type=-3, size=sizeof(this)
    int minRel;   // 最小相対値
    int curRel;   // 現在の相対値
    int maxRel;   // 最大相対値
};

struct DISPLAYCONFIG_SET_DPI {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;  // type=-4, size=sizeof(this)
    int relativeVal;  // 設定する相対値
};
```

### DPIスケール値の計算

- Windows は推奨値 (recommended) を基準とした相対値でスケールを管理
- スケール段階: 100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500 (%)
- `relVal = targetIndex - recommendedIndex` で目標スケールの相対値を算出
- `recommendedIndex = currentIndex - currentRelativeValue` で推奨スケールのインデックスを逆算

### DPIレスポンシブ対応

コンパクトなユーティリティのため、DPI増分の一部だけをレイアウトに反映する減衰スケーリングを採用:

```cpp
// レイアウト: DPI増分の25%を反映
int effective = 96 + (dpi - 96) / 4;

// フォント: DPI増分の33%を反映（可読性確保）
int effective = 96 + (dpi - 96) / 3;
```

| DPI | 線形倍率 | レイアウト倍率 | フォント倍率 |
|-----|---------|--------------|-------------|
| 100% (96) | 1.00x | 1.00x | 1.00x |
| 125% (120) | 1.25x | 1.06x | 1.08x |
| 150% (144) | 1.50x | 1.13x | 1.17x |
| 200% (192) | 2.00x | 1.25x | 1.33x |

### DPI変更時の動的リビルド

DPI変更後にウィンドウレイアウトを即座に再構築:

1. **`WM_DPICHANGED`** — システムから新DPIを受信し、即座に `RebuildLayout(newDpi)` を実行
2. **`WM_DISPLAYCHANGE`** + タイマー — フォールバックとして500ms後にリフレッシュ
3. **`RebuildLayout()`** が行う処理:
   - レイアウト定数 (BTN_W, BTN_H 等) を新DPIで再算出
   - フォントを新サイズで再作成、全ボタンに適用
   - 全ボタンの位置・サイズを `SetWindowPos` で再配置
   - ウィンドウサイズをボタン配置から算出し、実測した枠サイズを加算して画面中央に配置

### ウィンドウサイズ計算

`AdjustWindowRectExForDpi` ではなく、実際のウィンドウ枠サイズを実測して算出:

```cpp
RECT rcClient, rcWindow;
GetClientRect(hWnd, &rcClient);
GetWindowRect(hWnd, &rcWindow);
int frameBorderW = (rcWindow.right - rcWindow.left) - (rcClient.right - rcClient.left);
int frameBorderH = (rcWindow.bottom - rcWindow.top) - (rcClient.bottom - rcClient.top);
int finalW = clientW + frameBorderW;
int finalH = clientH + frameBorderH;
```

### タスクトレイ

- `Shell_NotifyIconW` で通知領域にアイコンを登録
- `WM_TRAYICON` (= `WM_USER + 1`) でクリックイベントを受信
- 左クリック: ウィンドウ表示/非表示トグル
- 右クリック: `TrackPopupMenu` で「Exit」メニュー表示
- `WM_CLOSE` はウィンドウを非表示にするだけ（アプリは終了しない）
- `WM_DESTROY` で `RemoveTrayIcon()` を呼びアイコンを削除

## プロジェクト構成

```
DisplayScaleChanger/
├── DisplayScaleChanger.sln
├── DisplayScaleChanger.md          (このファイル)
└── DisplayScaleChanger/
    ├── DisplayScaleChanger.vcxproj
    ├── main.cpp                    (全ソースコード)
    ├── resource.h                  (IDI_APPICON = 101)
    ├── app.rc                      (リソースファイル)
    └── app.ico                     (アイコン: 48/32/16px, 青・緑・橙の3色四角)
```

## ビルド

1. `DisplayScaleChanger.sln` を Visual Studio で開く
2. 構成: **Release | x64**
3. ビルド → ソリューションのビルド

### リンク依存

- `Shcore.lib` — GetDpiForMonitor
- `shell32.lib` — Shell_NotifyIcon (タスクトレイ)
- `user32.lib`, `gdi32.lib` — 標準 Win32

## 開発メモ

- `SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)` をエントリポイント冒頭で呼び出し
- アダプターID (LUID) はセッション固有で変動する可能性あり
- `SetDpiScale` 関数は直接使われていないコードパスあり（`WM_COMMAND` 内で直接 `DisplayConfigSetDeviceInfo` を呼び出し）
- 識別オーバーレイは `WS_EX_LAYERED` + `SetLayeredWindowAttributes(alpha=220)` で半透明表示
- スケールボタンのサポート範囲チェック: `relVal >= minRel && relVal <= maxRel`
