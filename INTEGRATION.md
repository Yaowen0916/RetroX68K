# RetroX68K 整合報告（2026-12-14）

目標：PC 復活 90 年代 MIDI game。RetroDOS / RetroPC98 / RetroX68K
UI 同步、引擎分開、GameDB 共用格式。私人研究、不散布資產；
本包不含 ROM、磁碟映像或遊戲資產（惡魔城磁碟未打包）。

## 架構

```
RetroX68K.exe（啟動器，Win32，F1/F2，掃 GAME\<代號>\ + Info\）
  └─ engines\neetan.exe --settings engines\neetan.conf --machine X68000
       --midi external --midi-device "SC-8850"
       --fdd1 <Disk1> [--fdd1 <Disk3+>...]
       --fdd2 <Disk2> [--fdd2 <Disk3+>...]
       [--hdd1 <SASI/SCSI .hdf>] [--hdd2 <.hdf>]
       neetan fork（neetandev/neetan，BSD-3；gui+x68k，mt32/sc55 關閉）
       遊戲 → CZ-6BM1 / YM3802 模擬 → external MIDI sink → WinMM → SC-8850
GameDB：rusty-port/retrodos/gamedb（X68K profile + DRACULA_X68K，32 筆 PASS）
```

誠實標示：引擎是外部引擎（emulator-based neetan fork），**不是原生
recomp**；clean-room recomp 仍是願望清單。致謝 neetandev。

## 引擎 fork 變更（engine-src/，patch：neetan-external-midi.patch）

上游基準：neetandev/neetan e0e0dfc（2026-12-13）。24 檔 +232/-14
（另新增 external_midi.rs 約 400 行）。

1. `crates/device/src/external_midi.rs`（新，clean-room）：
   - 原始 byte parser（running status、SysEx 組裝、realtime 不干擾）
   - worker thread + mpsc 佇列，不 block 模擬 thread
   - Windows WinMM FFI（`#[allow(unsafe_code)]` 隔離於此模組）：
     裝置列舉、**子字串選裝置**（如 `SC-8850`，USB 編號漂移不影響）、
     找不到就大聲失敗、**不偷退內建音色**；短訊息 + SysEx long msg；
     panic = CC64/120/123/121 全 channel + midiOutReset；Drop 自動 panic
   - 非 Windows：counting/dump stub（`RETROX68K_MIDI_DUMP=<path>` 錄 byte）
2. `common`：`StartupCapabilities.external_midi` +
   `Machine::install_external_midi(substring)`（預設不支援）
3. `machine_x68k`：capability true；bus 持有 sink；
   `generate_audio_samples` 每幀 flush YM3802 capture → sink.feed()
   （OPM/ADPCM 照常混音，MIDI 與 FM 並存）
4. `machine_factory`：`MidiDevice::External`（`--midi external`）、
   新設定 `midi-device`（`--midi-device <子字串>`，ValueKind::Text
   新種類 + UI 文字列 draw_text + 七語言條目）；
   未指定時依序讀 `RETROX68K_MIDI_DEVICE`、`RETRODOS_MIDI_DEVICE`，
   預設 `SC-8850`
5. UI editor/config 全 match 補 Text 分支（CLI placeholder、discovery、
   fields、inherited、section_rows、browse）

## UI / 包裝

- `RetroX68K.exe` 啟動器（src/RetroX68K.c，zig 交叉編譯 PE32+ GUI）：
  掃 `GAME\<代號>\` 媒體、`Info\<代號>.ini/.jpg`、F1 說明、F2 設定
  （MIDI 裝置子字串預設 SC-8850、機型已傳 `--machine`、邊條概念）、
  Enter 啟動、指令預覽；缺引擎/缺可用媒體跳警告不假啟動。
  媒體不再 positional：Disk1→FDD1、Disk2→FDD2，Disk3+ 同時註冊兩台
  換片清單（右Ctrl+1/2）；`.hdf` 分類為 `--hdd1/--hdd2`，Info 可用
  `Hdd=`/`Hdd2=` 指定；`.hdi`/`.hds` 明確警告且不傳給引擎
- GameDB：X68K platform profile + DRACULA_X68K（status=external、
  engine.kind=external、validation=intake、MIDI 路徑標 unknown 待實機）
- 建置：`build-engine.bat`（Chang Windows 機，Rust+MSVC）或
  `.github/workflows/build-engine-windows.yml`（windows-2025 runner，
  產出 artifact 含 engines\neetan.exe + SDL3.dll）

## 驗證（已做 / 未做）

已做：
- `cargo check -p device -p machine_x68k -p machine_factory` PASS（Linux）
- `cargo check --no-default-features --features gui,x68k` PASS（Linux，
  含 UI Text 分支；mt32/sc55 關閉 → BSD-3 組合）
- Windows 交叉 check：`cargo check -p device -p machine_x68k
  -p machine_factory --target x86_64-pc-windows-gnu`（zig cc linker）
  PASS——WinMM FFI 在 Windows target 編譯通過
- 啟動器 zig 編譯 + dummy fixture 掃描/指令組裝自測 PASS：
  2 片（FDD1+FDD2）、3 片與 5 片（Disk3+ 雙清單）、HDD-only、
  2 片+MiSTer SASI `.hdf`、`.hdi`/`.hds` 不傳入
- GameDB validate PASS 32 筆、gen_f1 --check PASS

未做（誠實）：
- **Windows neetan.exe 尚未產出**：VM 無 MSVC/SDL3 Windows 建置環境，
  Linux SDL3-from-source build script 亦失敗（缺相依）；需 Chang 在
  Windows 跑 `build-engine.bat`，或推 GitHub 用 workflow 產 artifact
- **SC-8850 未實機出聲**：惡魔城選 SC-55 模式 → SC-8850 是 M0 驗收，
  待引擎 exe + Chang 自備 ROM/磁碟實測
- YM3802 click counter/timer 細節（魔法大作戦）未驗；MIDI 與 FM
  約 50ms 時序差 v1 可接受，v2 timestamp queue 對齊
- 啟動器 GUI 未在 Windows 實跑；封面只偵測未顯示；F2 機型已傳
  `--machine`，邊條仍是概念設定；MiSTer `.hdf` 尚未以 Chang 的
  實際檔案實機開機驗證（不需上傳大檔，本機放 GAME 目錄測試）

## Chang 實機步驟

1. Windows 裝 Rust（rustup）+ MSVC Build Tools，跑 `build-engine.bat`
   → `engines\neetan.exe`（+ SDL3.dll）
2. 自備 X68000 ROM 放 `engines\roms\x68k\`；惡魔城 Disk1/2 放
   `GAME\DRACULA_X68K\`。兩片同時掛 FDD1/FDD2，不需換片、不需 HDD
3. SC-8850 接 USB-MIDI 開機；執行 `RetroX68K.exe` → Enter
   （或直接 `engines\neetan.exe --settings engines\neetan.conf
   --machine X68000 --midi external --midi-device "SC-8850"
   --fdd1 <Disk1> --fdd2 <Disk2>`）
4. 惡魔城開機選單選 **3. SC-55** → SC-8850 出聲即 M0 驗收；
   log 應印 `External MIDI output: <裝置名>`，找不到裝置會明說
   可用清單（不會偷退內建音色）
5. 成功後：external MIDI 功能整理 PR 回上游致謝 neetandev；
   GameDB DRACULA_X68K validation 升級、identity 補錄

## 鍵盤／搖桿與惡魔城 MIDI 選擇（補充）

詳見 CONTROLS_zh-TW.md。重點：Xbox A=按鈕1、B=按鈕2、十字鍵/左搖桿
方向；無手把方向鍵+Z/X fallback；XF1=F11；引擎全螢幕右Ctrl+Enter。
惡魔城開機音源選單選 **3（SC-55/GS）** 給 SC-8850，隱藏 GM 為
F11(XF1)+G；黑屏載入久正常。啟動器已修正傳 `--settings
engines\neetan.conf --machine X68000`（F2 機型 super/xvi 映射），
internal 模式改傳 `--midi none`；engines/config/x68k.conf 預設
external + SC-8850，roms/x68k/ 放自備 ROM。


## 換片、HDD 與 MiSTer .hdf（2026-12-14 補強）

- 惡魔城兩片 DIM 已足夠：Disk1=`--fdd1`、Disk2=`--fdd2`，同時在線，
  不需換片，也不必先找 HDD。
- 3 片以上：Disk3+ 同時註冊到 FDD1 與 FDD2 的換片清單；遊戲中
  右Ctrl+1 開 FDD1 選碟、右Ctrl+2 開 FDD2 選碟。
- `.hdf` 掃描分類為 HDD（`--hdd1`，第二顆 `--hdd2`），Info 可用
  `Hdd=`（=`Hdd1=`）、`Hdd2=` 指定，`Hdd=none` 停用自動掃描；
  HDD-only 目錄也可啟動。`.hdi`（PC-98）與 `.hds`（SCSI）只警告、
  不傳給引擎，避免誤掛。
- MiSTer / DE10 X68000 `.hdf` 已確認是 SASI 不是 SCSI：預設測試路徑
  為原版 X68000 10MHz（`Machine=x68000`）+ 原版 IPL/CGROM，
  不要求 SCSI ROM；256-byte sector，大小須恰為
  10,441,728 / 20,748,288 / 41,496,576 bytes。不用上傳，
  本機放 `GAME\<代號>\` 即可測試；能否開機仍看映像內容與 SRAM 設定。
- SUPER/XVI `.hdf` 是內建 SCSI 512-byte sector raw（128 KiB 倍數），
  需對應 IPL + SCSI ROM + CGROM；MiSTer SASI `.hdf` 不要配 SUPER/XVI。
- Chang 補充現有 HDF 都是 10MB，預期精確大小 10,441,728 bytes；
  後續滑鼠遊戲以 `GAME\<代號>\` + `Machine=x68000` + `Hdd=` 測試，
  必要時 `Disks=none` 純 HDD 開機，滑鼠遊戲 Info 寫 MouseCapture=on 啟動自動捕捉（右Ctrl+M 釋放）。實際檔案
  等上傳後再驗內容、開機與滑鼠，不先假設。
- 儲存區分：原版 X68000 = SASI HDD；SUPER/XVI = SCSI HDD +
  SCSI CD-ROM（ISO/CUE/CCD、CDDA、右Ctrl+3 換片）。啟動器已預留
  `.iso/.cue` 掃描與 Info `Cdrom=` → 重複 `--cdrom`，僅 SUPER/XVI
  傳入；此 CD 路徑尚未實測。本次 SASI HDF 不需 SCSI/CD。

## 2026-12-14 21:17 三款 SASI HDF 整合（AB/Bubble/Garou）

材料：X68KBIOS.zip 只有 cgrom.dat（768KiB）+ SUPER iplrom.dat，
缺原版 IPL even/odd 與 SUPER scsiinsu.bin，三機型都開不了（未補齊前
不假啟動）。三款 INTAKE 報告在 `~/workspace/x68k-*/INTAKE.md`。

1. **Info/GAME/GameDB**：`ABURNER2_X68K`（10MB SASI、滑鼠、FM 無 MIDI）、
   `BUBBLE_BOBBLE_X68K`（10MB SASI、雙人、FM 無 MIDI、虛擬鍵盤開）、
   `GAROU_SP_X68K`（20MB SASI、SC-55 MIDI、MD 6 鍵）Info 條目 +
   GAME placeholder（只放說明，不含 HDF）；GameDB 入庫 3 筆
   （external/intake，validate PASS 37 筆，F1 產生器同步）。
2. **per-game MidiMode**：Info `MidiMode=external|off|internal` 優先於
   F2 全域；AB/Bubble `off` → `--midi none`（內建 FM，SC-8850 不響
   屬正常），Garou `external` + `MidiDevice=SC-8850`。
3. **第二支手把 → port B**：host 兩槽（先接=1P、次接=2P，保留到
   拔掉）、session 雙 port 推送、GUI overlay/manager 只認 1P、
   鍵盤 fallback 只餵 1P。**MD 6 鍵 PPI 協定**（`Joypad=md6` →
   `--x68k-pad md6`，opt-in）：port C bit4/bit5 SELECT 分頁
   A/B/C/X/Y/Z+START/MODE，含 page4/6 簽名與 ~1ms 閒置重置；
   預設 2button 不變。協定表依 XEiJ PPI/MegaDrive6ButtonPad 文件
   查證（チェルノブ轉接器配線），未抄程式碼。
4. **BIOS 缺檔閘門**：launcher 啟動前檢查 `engines\roms\x68k\`，
   逐檔點名缺檔（慣用檔名/大小/BLAKE3/放置路徑）不假啟動；
   大小比對、他槽慣用名不冒充（如 SUPER iplrom.dat 不充 XVI IPL），
   內容 BLAKE3 由引擎驗。媒體檔不存在同樣先提示。
5. 整合包稽核：無 X68K ROM、無 HDF/軟碟遊戲資產（engine-src 內
   上游 blank .d88 fixture 與 utils/*.rom 為 neetan 自帶，非遊戲資產）。

未驗（誠實）：BIOS 未齊未實際開機；Windows neetan.exe 待建置；
雙手把/MD6/SC-8850/滑鼠手感待 Chang 實機；餓狼弱強拳腳落點待
CONFIG 畫面確認；Bubble 的 USKCG.SYS 缺檔是否卡開機待驗。

### 快打旋風II' Champion Edition HDF（2026-12-14 22:05 入庫）

`SF2CE_X68K`：10MB SASI（10,441,728 B）純 HDD 開機，autoexec 自動進
StreetFighter2\!START.bat（m3+seqstd MIDI sequencer）。MIDI 為 GM
Level 1（GM.BLK/FM.BLK 雙音源），Info MidiMode=external +
MidiDevice=SC-8850；Joypad=md6（チェルノブ式，原版非公式支援；
官方 CPS 轉接器協定未實作）。GameDB validate PASS 38 筆。
config.sys 引用 \SYS\ 三檔但無 SYS 目錄，開機異常第一嫌疑。
INTAKE：~/workspace/x68k-sf2ce/INTAKE.md。未開機驗證（BIOS 未齊）。
