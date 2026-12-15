# RetroX68K — neetan fork（UI／包裝層）

引擎為 **neetandev/neetan 的 fork**，感謝 neetandev 原作；啟動器與整合為本專案。選單標題同樣標明 fork。

在 PC 上復活 1990 年代 MIDI 遊戲的一環：與 RetroDOS、RetroPC98 **UI 同步、
引擎分開**，共用 GameDB 格式（`../rusty-port/retrodos/gamedb/`）。
X68K 引擎是**外部引擎**（neetandev/neetan fork，開啟 mt32 內建 Munt、關閉 sc55；
mt32 開啟後引擎 binary 授權為 LGPL-2.1，見 engines\licenses\）
合成、改走 external MIDI WinMM），**不是原生 recomp**，誠實標示不混稱。
本包**不含任何 ROM、磁碟映像或遊戲資產**，私人研究、不散布資產。

## 語言與載入加速（2026-12-15 合併）

- UI 三語：選單按 **F3** 循環繁體中文→English→日本語（標題列與底部列顯示下一個語言），寫回 `RetroX68K.ini` 的 `Language=` 並立即重繪；F2「語言」下拉保留。文字立即切換，字體（微軟正黑體／Segoe UI／Yu Gothic UI）下次啟動套用，畫面與 F1 都會明寫，不假裝即時。不用簡體。遊戲中 F11 仍是 guest 的 XF1 鍵，不受影響。
- 選單 UX（P0+P1）：記住上次選擇與捲動（ini `LastGame=`/`LastScroll=`，F5 重新掃描也保持原選擇）；清單每列有狀態徽章「可玩／缺媒體／未就緒」（掃描時依媒體＋引擎＋BIOS＋mt32 模式的 MT-32 ROM 是否齊全計算，標題不再灰掉猜測），第二行是玩家語言（年・公司・MIDI 模式・有存檔，年/公司可由 Info `Year=`/`Company=` 覆寫、已知五款有內建值）；右側封面約占右欄 1/3 高，詳細先三行（能不能啟動／音樂／特別操作，缺媒體直接寫下一步：放自備映像到 `GAME\<代號>\` 按 F5），再接遊戲介紹（Info `Description=/DescriptionEn=/DescriptionJa=` 可自訂），掛載數等工程小字收在最後，其餘操作在 F1。
- F2 設定分組：【畫面】語言／濾鏡／CRT 五參數／邊條、【聲音】MIDI 模式／裝置／MIDI In、【操作】機型／載入加速／HostDir 模式／虛擬鍵盤／掛載資訊視窗；改離全域預設的列尾有 ● 標記（即時更新，逐款 Info 覆寫不在此標）。
- 載入加速統一成 F2 一個下拉（舊「開機加速」勾選併入，不再重複）：**關／自動 Warp**（黑畫面隨時快進）**／開機 Warp**（只開機前幾分鐘，惡魔城預設）**／Tab 手動**（按住 Tab 快進，只在此模式占用 Tab，Human68k 打字不受影響）。加速期間音訊與 MIDI 靜音防掛音，畫面出現恢復原速；右Ctrl+F 任何模式可快進。逐款 Info `LoadAccel=` 覆寫，舊 `BootWarp=on/off` 仍相容。
- 音樂斷音修復：音訊緩衝 50→120ms、外部 MIDI 80ms 延遲對齊 FM（引擎重編後實機待驗）。
- 虛擬日文鍵盤：開發中、預設關、全螢幕邊條才出現（右Ctrl+K），有需要的人在 F2 開。
- Human68k 可用實體鍵盤打字；`.hds` SCSI 映像需 SUPER/XVI + SCSI ROM，目前不直接掛載。
- MMDSP/MDX HostDir：Info 寫 `HostDir=D:\MDX` 後，固定目錄啟動前同步成 `saves\<CODE>\hostdir.hdf` 掛 HDD2 SCSI 資料盤（機型強制 SUPER/XVI、原目錄不直接掛載、`HostDirMode=readonly` 預設保護音樂庫、readwrite 只寫回變更檔並先備份）；開機盤須 SCSI 格式或系統軟碟。建構器自測與獨立解析驗證通過，MMDSP 實機讀盤待驗。詳見 `MDX_HOSTDIR.md`，範例 `Info\MMDSP_X68K.ini.example`。

## 目錄佈局

```
RetroX68K.exe            啟動器（src\RetroX68K.c，純 Win32）
RetroX68K.ini            F2 設定（使用者資料，更新包不覆蓋）
GAME\<代號>\             自備軟碟映像（.dim/.xdf/.hdm/.d88）+ 可選 .hdf HDD
  DRACULA_X68K\          惡魔城：放入 Disk 1、Disk 2（不需 HDD）
  ABURNER2_X68K\         After Burner II：SASI 10MB HDF（滑鼠遊戲，啟動自動捕捉、左鍵射擊，右Ctrl+M 釋放；FM 無 MIDI）
  BUBBLE_BOBBLE_X68K\    泡泡龍：SASI 10MB HDF（雙人、FM 無 MIDI）
  GAROU_SP_X68K\         餓狼傳說 Special：SASI 20MB HDF（SC-55、MD 6 鍵）
  SF2CE_X68K\            快打旋風II'：SASI 10MB HDF（GM MIDI、MD 6 鍵）
Info\<代號>.ini/.jpg     自備標題/Disks=/Hdd=/逐款覆寫 + 封面
engines\neetan.exe       外部引擎（主線建置後放入，啟動器不含引擎）
engines\roms\x68k\       自備 IPL + CGROM（SUPER/XVI 另加 SCSI ROM）
saves\<代號>\            預留存檔目錄（引擎實際使用方式待定案）
src\RetroX68K.c          啟動器原始碼
engine-src\              neetan fork（主線維護，勿由 UI 層修改）
```

## 使用方式

1. 把自備合法軟碟映像放進 `GAME\DRACULA_X68K\`（檔名排序即 Disk 順序，
   Disk 1 在前；或在 `Info\DRACULA_X68K.ini` 用 `Disks=檔1;檔2` 指定）。
   **惡魔城只有兩片：Disk1 掛 FDD1、Disk2 掛 FDD2，同時在線，不需換片，
   也不需要先找 HDD 才能玩。**
2. 多片遊戲（3 片以上）：Disk1/Disk2 先掛 FDD1/FDD2，Disk3 以後同時註冊到
   兩台磁碟機的換片清單。遊戲要求換片時，**右Ctrl+1** 開 FDD1 選碟、
   **右Ctrl+2** 開 FDD2 選碟，任一台都能換到 Disk3+。
3. HDD 是可選項，不是惡魔城前置條件。`.hdf` 直接放同一遊戲目錄
   `GAME\<代號>\` 會自動分類：第一顆 `--hdd1`、第二顆 `--hdd2`；
   也可在 `Info\<代號>.ini` 明確寫 `Hdd=檔名.hdf`、`Hdd2=檔名.hdf`
   （`Hdd=none` 可停用自動掃描）。不要把 `.hdf` 當軟碟。
4. 自備 X68000 ROM 放 `engines\roms\x68k\`；確認 `engines\neetan.exe`
   已建置放入。執行 `RetroX68K.exe`：↑↓ 選擇、**Enter 啟動**、F1 說明、
   F2 設定、F3 語言、F5 重新掃描、Esc 離開；「指令預覽」可先看實際啟動指令。

啟動指令範例（惡魔城兩片）：

```
engines\neetan.exe --settings engines\neetan.conf --machine X68000 \
  --midi external --midi-device "SC-8850" \
  --fdd1 "GAME\DRACULA_X68K\Disk1.dim" \
  --fdd2 "GAME\DRACULA_X68K\Disk2.dim"
```

三片以上會重複 `--fdd1/--fdd2` 註冊換片清單；有 HDD 再加 `--hdd1/--hdd2`。
不再把所有媒體當 positional 參數。

## MiSTer / DE10 現成 .hdf 相容性

不用上傳大檔，先在本機把現成 `.hdf` 放進 `GAME\<代號>\` 測試即可；
若要從 HDD 開機，該目錄不要同時放會優先開機的軟碟，或用 `Disks=`／
`Hdd=` 明確指定媒體組合。啟動器只負責正確掛載，是否能開機仍取決於
映像本身是否可開機、SRAM 開機設定與 Human68k 內容。

| 映像 | 介面 | RetroX68K 機型 | ROM | 格式要求 |
|---|---|---|---|---|
| MiSTer X68000 `.hdf` | SASI | 原版 `x68000` | 原版 IPL + CGROM | headerless raw；256-byte sector；檔案大小須恰為 10,441,728（10MB）、20,748,288（20MB）或 41,496,576（40MB）bytes |
| SUPER/XVI `.hdf` | 內建 SCSI | `super` / `xvi` | 對應 IPL + SCSI ROM + CGROM | headerless raw；512-byte sector；大小須為非零 128 KiB 倍數 |
| `.hds` | SCSI（MiSTer/XM6 等） | 目前不直接支援 | — | neetan X68000 HDD 只接受 `.hdf` 副檔名；啟動器會警告且不誤掛。不要只改副檔名就假設相容 |
| `.hdi` | PC-98 SASI/IDE | 不支援 | — | 有 PC-98 檔頭，不是 X68000 HDD；啟動器會警告且不傳給引擎 |
| ISO/CUE/CCD | SCSI CD-ROM | 只有 `super` / `xvi` | 對應 IPL + SCSI ROM + CGROM | 啟動器預留 `--cdrom`（可重複，右Ctrl+3 換片，含 CDDA 路徑），**尚未實測**；原版 SASI 機型不傳入 |

Chang 已確認 HDF 是 SASI 不是 SCSI。**預設測試路徑就是原版 X68000
10MHz + SASI HDF，只需原版 IPL + CGROM，不要求 SCSI ROM。**
Chang 現有 HDF 都是 10MB，正好對應 SASI 最小固定容量；預期檔案大小
應為 **10,441,728 bytes**。若大小不是這個數字，先不要改副檔名硬掛，
回報實際 bytes 再判斷。測試滑鼠遊戲時可新建 `GAME\<代號>\`，只放該
10MB `.hdf`，Info 寫 `Machine=x68000`、`Hdd=檔名.hdf`；若目錄同時有
軟碟但想純 HDD 開機，再加 `Disks=none`。啟動器詳情應顯示 HDD1，
指令預覽應只有 `--hdd1`（無 `--fdd1/--fdd2`）；進遊戲後用
**右Ctrl+M** 切換滑鼠捕捉；滑鼠遊戲（After Burner II，Info MouseCapture=on）啟動自動捕捉，點遊戲畫面也可捕捉。實際檔案上傳後再驗內容與開機，不先假設。

重點：MiSTer 的 `.hdf` 是 SASI，所以 F2／Info 機型要選原版 `x68000`，
不要選 SUPER/XVI；SUPER/XVI 會把同一檔案當 512-byte SCSI raw 解讀，
即使大小剛好能載入，內容也會錯位。反過來，真正的 SCSI raw `.hdf`
要選 SUPER/XVI 並備齊對應 IPL、SCSI ROM 與 CGROM。

儲存介面要分清：原版 X68000 是 SASI HDD；SUPER/XVI 才有內建 SCSI，
同時支援 SCSI HDD 與 SCSI CD-ROM。Chang 這次的 SASI HDF 不需要
SCSI，也不需要 CD。CD 映像放 `GAME\<代號>\` 的 `.iso/.cue` 會被掃描，
或在 Info 寫 `Cdrom=disc1.cue;disc2.iso`（`.ccd` 請用 `Cdrom=` 明確指定，
避免旁邊的 `.img` 被當軟碟）；只有機型為 SUPER/XVI 時才傳 `--cdrom`，
遊戲中右Ctrl+3 換片。此路徑是設計預留，ISO/CUE/CDDA 尚未實機驗證。

MIDI 路徑：遊戲 → YM3802 → WinMM → SC-8850（F2 可改裝置子字串，
預設 `SC-8850`；逐款覆寫在 `Info\<代號>.ini` 的 `MidiDevice=`）。
**逐款 `MidiMode=external|mt32|off|internal`** 已支援並優先於 F2 全域：
`mt32` = 內建 Munt（`--midi mt32 --mt32-roms engines\roms\mt32`），
自備 `MT32_CONTROL.ROM` + `MT32_PCM.ROM` 放 `engines\roms\mt32\`，
缺檔啟動器跳提示不假啟動。惡魔城無逐款覆寫，F2 設 `mt32` 即切換
（遊戲音源選單選 2 LA；external 時選 3 走 SC-8850）；餓狼/快打逐款
固定 external、After Burner/泡泡龍 off，不受 F2 mt32 影響。
FM-only 的 After Burner II／泡泡龍設 `off`（不裝 MIDI 板，
SC-8850 不響屬正常），餓狼傳說 Special（SC-55）與快打旋風II'（GM Level 1）設 `external`。
引擎端實作與實機驗證由主線進行，未確認前不宣稱已通。

**MIDI In（2026-12-15）**：F2 新增「MIDI In 裝置」下拉，預設
`None`（不開啟任何輸入裝置）；選了 MIDI keyboard 後，引擎以 WinMM
`midiIn` 收 bytes（含 SysEx）餵 YM3802 receive FIFO，Human68k
sequencer／MMDSP 可錄音。選了輸入裝置就會安裝 CZ-6BM1 MIDI 卡，
即使 `MidiMode=off` 或 `mt32` 也一樣（輸出路徑不變）；存於
`RetroX68K.ini` 的 `MidiInDevice=`，以 `--midi-in-device` 傳引擎。
實機 keyboard 進 sequencer／MMDSP 尚待 Chang 驗證，未確認前不宣稱已通。

**BIOS 缺檔不假啟動**：啟動前檢查 `engines\roms\x68k\`，缺哪檔
（檔名/大小/BLAKE3/放置路徑）直接跳提示。只有 `cgrom.dat` +
SUPER `iplrom.dat` 時三機型都開不了（原版缺 IPL even/odd、
SUPER 缺 `scsiinsu.bin`、XVI 缺 `iplromxv.dat`+`scsiinco.bin`），
啟動器會逐檔點名。媒體檔不存在（placeholder）同樣先提示。
檢查是大小比對（檔名不拘、他槽慣用名不冒充），內容 BLAKE3
由引擎啟動時驗。

**雙手把 + MD 6 鍵**：第一支手把=1P（port A）、第二支=2P
（port B）；Info `Joypad=md6` 開 MD 6 鍵 PPI 分頁協定
（餓狼傳說 Special、快打旋風II'），預設一般 2 鍵不變。詳 CONTROLS_zh-TW.md。

## 鍵位與 F2（誠實標示）

- **Alt+Enter 全螢幕**：由引擎內建 GUI 處理，啟動器不攔截。
- **F11／F12**：RetroDOS 分別是濾鏡／資源金手指；X68K 的 F11 是
  guest XF1（F12=XF2），永不占用；無 F12 金手指，啟動器不宣稱
  語意相同。Alt+Enter 與右Ctrl+Enter 都切換全螢幕。
- **F2 機型**：`x68000`／`super`／`xvi` 已傳 `--machine`；MiSTer SASI
  `.hdf` 必須用原版 `x68000`。全螢幕邊條仍是概念設定，只存
  `RetroX68K.ini`，尚未傳給引擎。
- 封面目前只偵測 `Info\<代號>.jpg` 是否存在，尚未在啟動器內顯示圖片。

## 建置／套用順序

1. 啟動器（任一順序，獨立）：`build.bat`（Windows，需 zig 在 PATH）或
   `./build.sh`（Linux 交叉編譯，zig 預設 `~/workspace/zig-x86_64-linux-0.14.1/zig`，
   可用 `ZIG=` 覆寫）。產出 `RetroX68K.exe`（GUI subsystem）。
2. 引擎：主線在 `engine-src\` 建置 neetan fork，產出放 `engines\neetan.exe`。
3. 使用者資料（`GAME\`、`Info\`、`RetroX68K.ini`、`saves\`、`engines\roms\`）永遠不被
   更新包覆蓋；更新只換 `RetroX68K.exe` 與 `engines\neetan.exe`。

## GameDB

`DRACULA_X68K`、`ABURNER2_X68K`、`BUBBLE_BOBBLE_X68K`、
`GAROU_SP_X68K`、`SF2CE_X68K` 已入共用 GameDB（X68K profile + external 條目，
validation overall=intake）：`../rusty-port/retrodos/gamedb/`
（`python3 validate_gamedb.py` 驗證，`python3 gen_f1.py` 產生 F1 列表）。

## 致謝與授權

- 引擎：**neetandev / neetan**（https://github.com/neetandev/neetan），
  BSD-3-Clause（見 `engine-src\LICENSE`）；散布引擎二進位時須保留其
  版權聲明與免責條款，且不得以其名義背書。
- 啟動器（本目錄 UI 層）為私人研究用途；不含、不散布任何遊戲資產，
  磁碟與 ROM 一律使用者自備合法副本。

## 虛擬日文鍵盤（F2，預設關）

沒有日文鍵盤也能按 XF1-XF5/OPT 等特殊鍵：F2 逐款開啟
（或 Info `VirtualKeyboard=on`），開啟時金手指停用（X68K 目前無
金手指，且 F11 是 guest XF1 永不占用），全螢幕左右黑邊特殊鍵邊條、
右Ctrl+K 開關，Alt+Enter／右Ctrl+Enter 全螢幕保留。引擎 GUI 邊條
已實作（2026-12-14）：非模態（遊戲不暫停、實體鍵盤不失效）、啟動
當下即存在、1920x1080 每側 240px（遊戲 1440x1080 不被遮）、視窗
4:3 無側邊空間時底部兩列抽屜、OPT.1/2 點按黏滯、鎖定鍵 host 端
高亮（不假裝 guest LED 同步）、短點保底 100ms（自按下起算，長按
放開不延遲）、邊條點擊不轉發 guest 滑鼠、顯示邊條時暫停相對滑鼠
捕捉並顯示 OS 游標（隱藏時還原）。標籤 ASCII，日文名在程式註解。
未驗：真 Windows 全螢幕手感、SC-8850 實機、惡魔城 XF1+G 等組合
需 Chang 實機確認。PC-98 版詳見 koukai2-pc98/VIRTUAL_KEYBOARD.md。

## 濾鏡（F2，2026-12-15）

F2「濾鏡 Filter」完整列表（存 `RetroX68K.ini` 的 `Filter=`，Info
`Filter=` 可逐款覆寫，預設 `crt`）：

| Filter | 畫面 | 傳給引擎 |
|---|---|---|
| `original` | Original 原始像素 | `--crt off --scaling nearest` |
| `bilinear` | 雙線性平滑 | `--crt off --scaling bilinear` |
| `pixelart` | Pixelart 銳利像素 | `--crt off --scaling pixelart` |
| `crt` | CRT（像 SSF2T） | `--crt on --scaling pixelart` |

之前 F2 只露出 CRT 參數列，Original／Bilinear／Pixelart 被藏起來，
看起來像只剩 CRT；引擎本來就有這些模式。遊戲中也可按
右Ctrl+C 開/關 CRT、右Ctrl+S 循環 nearest／bilinear／pixelart。

CRT 參數同樣存 `RetroX68K.ini`（使用者資料，更新包不覆蓋），
啟動時傳引擎 `--crt-scan/--crt-curve/--crt-mask/--crt-glow/--crt-vignette`：

| 列 | 範圍 | 預設 | ini（Info 可逐款覆寫） |
|---|---|---|---|
| 掃描線 Scanline | 0–100% | 60% | `CrtScan` |
| 曲率 Curvature | 0–100% | 30% | `CrtCurve` |
| 磷光罩 Phosphor mask | 開/關 | 開 | `CrtMask` |
| 輝光 Glow | 開/關 | 開 | `CrtGlow` |
| 暗角 Vignette | 開/關 | 開 | `CrtVignette` |

引擎 present shader 實作：桶形曲率（四角落入管外變黑）、掃描線強度
（60% = 原 neetan 調校）、dot-triad 磷光罩開關、單 pass 輝光近似
（四斜向取樣 bloom）、暗角。composite（NTSC）模式共用曲率/輝光/暗角，
掃描線/磷光罩只作用 RGB CRT 模式。參數打包進既有 uniform padding 字，
layout 不變；SPIR-V/DXIL 已重編，metallib 待 mac 工具鏈重編
（舊版在 mac 上仍是平面 CRT，不會壞）。真 Windows 視覺待 Chang 確認。
