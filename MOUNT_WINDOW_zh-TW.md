# 掛載資訊第二視窗 + 引擎 IPC（2026-12-15 實作，未實機驗證）

設計來源：`~/workspace/proactivity/無UI直啟與掛載資訊視窗設計-20261215.md`。
本文件記錄實作結果與誠實分界：**已交叉編譯與單元測試，未在 Windows 實機驗證**。

## 使用者看到的

- 第二視窗「掛載資訊 / Mounts / マウント」：FD1 / FD2 / HDD1 / HDD2 / CD 五槽，
  每列顯示預測字母、映像路徑、狀態（已掛載/未掛載）。
- 頂部顯示開機碟（FD1 或 HDD1）與機型。
- FD1/FD2/CD：**退片**與**更換…/插入…**（檔案選擇對話框，初始目錄為遊戲目錄）。
- HDD1/HDD2：只顯示狀態，按鈕灰掉寫「停機後更換」——write-through 映像
  中途退片會損壞檔案系統，引擎端也直接拒絕 `mount/eject hdd*`。
- 關閉第二視窗不影響遊戲；引擎結束時第二視窗自動關閉。
  全螢幕時第二視窗留在桌面（Alt+Tab 可見），遊戲內 RightCtrl+1/2/3 換片照常，
  兩邊靠 0.5 秒狀態輪詢同步（第二視窗掛的新片也會進引擎換片清單）。
- 開關：
  - 無 UI 直啟（`RetroX68K.exe DRACULA_X68K`）預設開，`--no-mount-window` 關。
  - 有 UI 啟動：F2「掛載資訊第二視窗」勾選（`RetroX68K.ini` 的 `MountWindow=`，
    預設關）；`--mount-window` 可強制開（例：`RetroX68K.exe --mount-window` 開選單）。
  - 沒開第二視窗時引擎完全不開 socket。

## 預測字母（重要，含一處修正）

開機碟永遠是 A:，字母在開機時定死，換片不重配。

| 開機方式 | FD1 | FD2 | HDD1 | HDD2 | CD |
|---|---|---|---|---|---|
| 軟碟開機 | A: | B: | C: | D: | 驅動決定 |
| HDD 開機 | B: | C: | A: | D: | 驅動決定 |

HDD 開機時 FD 是 **B:/C:**（Neo Kobe X68000 說明："if you boot from the hard
disk, the hard disk becomes A:, while the floppy drives become B: and C:"）。
先前選單詳情列寫的 C:/D: 已一併修正為 B:/C:，HDD2 預測 D:。
字母是**預測值**：HDD 分割數、RAM disk、SxSI/CD 驅動載入順序都可能再往後推；
視窗註腳有明寫。CD 掛載本身（ISO/CUE）仍未實測，視窗與檔案對話框都有標示。

## 架構

```
RetroX68K.exe（選單或直啟）
  │  決定開第二視窗時：組引擎指令多加 --ipc-port-file %TEMP%\retrox68k-mount-<pid>-<tick>.port
  ├─► engines\neetan.exe … --ipc-port-file <portfile>
  │     綁 127.0.0.1 隨機埠，產生 token，寫 "<port> <token>" 到 portfile
  └─► RetroX68K.exe --mount-child <portfile> <引擎pid> <標題> <遊戲目錄> <機型>
        讀 portfile → 連 IPC → 開第二視窗 → 每 0.5 秒 poll status
        引擎 pid 結束 → 自動關窗；使用者關窗 → 子程序結束，遊戲不受影響
```

- 第二視窗是啟動器的子程序模式（`--mount-child`，內部用），所以直啟的
  啟動器照樣立刻退出、多款遊戲可各有一個視窗、選單也不被卡住。
- token 由引擎產生、只經 portfile 傳遞，不出現在任何命令列上。
  （引擎也接受 `--ipc-token <text>` 明給，啟動器不使用。）
- 引擎 socket thread **永遠不碰 machine**：認證後的指令行進 channel queue，
  session 主迴圈每幀在安全點（`run_frame` 後、`update_overlay` 前）以
  `poll_ipc` 取出執行，reply 經 per-request channel 回 socket thread。
- 掛任意路徑的新片會加入該槽換片清單，RightCtrl+1/2/3 對話框與第二視窗一致。
  檔案不存在時拒絕且不動現有片（先檢查再 flush/插入）。

## IPC 協定（引擎 `crates/user_interface/src/ipc.rs`）

TCP 127.0.0.1 隨機埠，UTF-8，一行一指令（`\n` 結尾，上限 8192 bytes；
路徑不可含 tab/換行，可含空白）。第一行必須認證：

```
auth <token>               -> ok auth        （失敗 err auth 後斷線）
ping                       -> ok pong
status                     -> ok<TAB>boot<TAB>fd1<TAB>fd1<TAB><path|->
                               <TAB>fd2<TAB><path|-><TAB>hdd1<TAB><path|->
                               <TAB>hdd2<TAB><path|-><TAB>cd<TAB><path|->
mount fd1|fd2|cd <path...> -> ok mount fd1<TAB><path>   （失敗 err <原因>）
eject fd1|fd2|cd           -> ok eject fd1
mount|eject hdd1|hdd2      -> err hdd-not-removable: stop the game ...
其他                       -> err unknown-command: ...
```

- `boot` 是開機槽：啟動時 FDD1 有片 = `fd1`，否則有 HDD1 = `hdd1`，都沒有 = `none`
  （字母顯示 `-:`，不假裝預測）。
- 引擎 CLI：`--ipc-port-file <PATH>`（直啟模式才有效，manager 模式忽略）、
  `--ipc-token <TEXT>`（需搭配 port file）。綁定或寫 portfile 失敗時只警告、
  遊戲照跑，第二視窗顯示連不上。
- session 結束時引擎刪除 portfile；第二視窗關閉時也會刪（刪不到不算錯）。

## 改了哪些檔

引擎（`engine-src/`）：
- 新增 `crates/user_interface/src/ipc.rs`（server、協定、單元測試）。
- `crates/user_interface/src/session/media.rs`：`mount_floppy_path` /
  `mount_cdrom_path`（任意路徑）、`execute_ipc`、`poll_ipc` + 測試。
- `crates/user_interface/src/session.rs`：`ipc` / `boot_slot` 欄位，
  初始媒體就位後才啟動 IPC。
- `crates/user_interface/src/shell.rs`：主迴圈安全點 `poll_ipc`。
- `config.rs` / `config/layers.rs` / `manager.rs` / `lib.rs` /
  `shell/session_cycle.rs` / `src/bin/neetan.rs`：`--ipc-port-file` /
  `--ipc-token` 參數傳遞（manager 啟動不開 IPC）。

啟動器（`src/RetroX68K.c`、`build.sh`）：
- `RxSettings.mount_window`（ini `MountWindow=`）、F2 勾選、F1 說明三語。
- `rx_predict_letters`（含 HDD 開機 FD=B:/C: 修正，選單詳情列同步）、
  `rx_parse_ipc_status`，兩者有 native self-test。
- `rx_launch`：開視窗時加 `--ipc-port-file` 並 spawn `--mount-child` 子程序。
- 第二視窗本體（Win32 深色主題、五槽列、退片/更換/插入、檔案對話框、
  0.5 秒輪詢、引擎結束自動關閉）與 Winsock IPC client。
- WinMain 改 `CommandLineToArgvW` 解析：`--mount-window` /
  `--no-mount-window` / 遊戲代碼 / `--mount-child`（Unicode 安全）。
- `build.sh` 連結加 `-lws2_32 -lcomdlg32 -lshell32`。

未動：SCSI 目錄掛載（另一線）、zip 媒體、虛擬鍵盤、MT-32/MIDI 路徑。

## 驗證（誠實分界）

- 啟動器：`build.sh` zig 交叉編譯 Windows exe 通過；
  native self-test（`cc src/RetroX68K.c`）全 PASS，含新增的
  字母預測 + IPC status 解析檢查。
- 引擎：`cargo check -p user_interface --features x68k`（Linux 與
  x86_64-pc-windows-gnu target）通過；單元測試 7 項通過
  （IPC 認證/queue/token、status 形狀、任意路徑 mount/eject、
  HDD 與缺檔拒絕、`--ipc-*` 參數解析）；
  Windows `neetan.exe`（gui+x68k+mt32）交叉編譯完成並打包。
- **未實機驗證**：Windows 上第二視窗外觀/焦點、檔案對話框、實際換片後
  guest 是否認片、CD 掛載、全螢幕 Alt+Tab 行為，都要 Chang 實機確認。
  建議測法：直啟惡魔城看視窗出現 → FD2 退片再插入 Disk2 → 遊戲照常；
  HDD 遊戲（餓狼）確認開機碟 HDD1、FD 字母 B:/C:、HDD 按鈕灰掉；
  `--no-mount-window` 直啟確認沒視窗；關第二視窗確認遊戲不受影響。
