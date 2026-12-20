# RetroX68K 鍵盤／搖桿與惡魔城 MIDI 選擇

## 搖桿（Xbox 手把，引擎 neetan 內建）

X68000 原生兩按鈕搖桿。引擎對應（`session/input_events.rs`）：

| Xbox 手把 | X68000 搖桿 |
|---|---|
| 十字鍵 / 左搖桿 | 方向 |
| A（South） | 按鈕 1（trigger1） |
| B（East） | 按鈕 2（trigger2） |
| X / Y / LB / RB | 6 按鈕擴充（button C/X/Y/Z，X68K 多數遊戲不用） |
| Start / Back | Run / Select（6 按鈕擴充） |

手把接上時優先於鍵盤 fallback。**雙手把已支援**：第一支接上的=1P
（PPI port A）、第二支=2P（port B），各自保留槽位到拔掉為止；
GUI overlay 只認 1P，鍵盤 fallback 只餵 1P（2P 無鍵盤 fallback）。
泡泡龍雙人、餓狼傳說 Special VS 都靠這個 port B（待實機驗）。

## 鍵盤 fallback（無手把時，引擎內建）

| 鍵盤 | 搖桿 |
|---|---|
| 方向鍵 | 方向 |
| Z | 按鈕 1 |
| X | 按鈕 2 |
| C / V / B / N | 擴充 C/X/Y/Z |
| Space / Enter | Run / Select |

注意：fallback 鍵同時送進 X68000 鍵盤（方向鍵、Z、X 本身也是鍵盤輸入），
多數遊戲只讀其一，不衝突；若某遊戲同時讀兩邊，改接手把或用
`key.<HostKey> = <MachineKey>` 在 `engines/config/x68k.conf` 重映射。

X68000 特殊鍵：XF2–XF5 在主機鍵盤 **F12–F15** 位置；**XF1 就是 F11**（殼選單改 Ctrl+Tab，見下）。

## 引擎快捷鍵（右 Ctrl 為修飾鍵，左 Ctrl 歸遊戲）

| 鍵 | 功能 |
|---|---|
| 右Ctrl+Enter / Alt+Enter | 全螢幕切換 |
| 右Ctrl+M | 滑鼠捕捉開/關（滑鼠遊戲啟動自動捕捉，見下） |
| 右Ctrl+H | 快捷鍵清單 |
| 右Ctrl+1 / 2 | 軟碟機 1 / 2 直接換下一片（備用；平常走 殼 DISK 頁） |
| 右Ctrl+3 | SCSI CD-ROM 選碟（SUPER/XVI 預留，未實測） |
| 右Ctrl+5 / 9 | Quick save / load（記憶體快照，關閉即失） |
| 右Ctrl+R | Hard reset |
| 右Ctrl+F（按住） | 8 倍速快進（放開恢復；快進期間音訊/MIDI 靜音） |
| 右Ctrl+K | 虛擬日文鍵盤邊條顯示/隱藏（F2 開啟時） |
| 右Ctrl+C | CRT 濾鏡開/關 |
| 右Ctrl+S | 縮放循環 nearest（Original）/ bilinear / pixelart |
| 右Ctrl+Esc | 離開引擎 |

啟動前 F2「濾鏡 Filter」可選 `original` / `bilinear` / `pixelart` /
`crt`（預設 `crt`）；Info `Filter=` 可逐款覆寫。CRT 的掃描線、曲率、
磷光罩、輝光、暗角在 F2 下方五列調整。

遊戲中 **Ctrl+Tab 開殼選單**（英文 VIDEO／SOUND／CONTROL／DISK／CHEAT，上下選、左右調、Enter 確認、Ctrl+Tab／Esc 關，手把方向與肩鍵也可操作）：VIDEO 即時調 CRT／縮放／掃描線／曲率／遮罩／輝光／暗角／全螢幕（永久預設仍在啟動器 F2）；SOUND 音量（FM/ADPCM）／靜音，外接 MIDI 音量在音源機上調；CONTROL 死區／A-B 交換／鍵盤 fallback／滑鼠捕捉＋搖桿與按鍵對應表，SOUND 與 CONTROL 存 `engines\retrox68k-shell.ini` 下次沿用；DISK 看 FD1／FD2 目前片（第幾片／共幾片）與下一片，Next Disk／Eject 兩台各自，左右或 Enter 執行、滑鼠可點，沒片／沒有下一片會直接寫在列上；CHEAT 無內建金手指（選單裡有寫），有 Quick Save／Load、Send XF1、Hard Reset。**F11 = XF1**（遊戲鍵）；F12 是 XF2，無金手指。

## 換片與 HDD（不用先找 HDD 才能玩惡魔城）

- 惡魔城 Disk1/Disk2 由啟動器分別掛 `--fdd1` / `--fdd2`，兩片同時在線，
  **不需換片，HDD 不是必需品**。
- 3 片以上：Disk1/Disk2 先掛 FDD1/FDD2，Disk3+ 同時註冊到兩台磁碟機的
  換片清單。遊戲等換片時 殼會自動打開到 **DISK 頁**（該台的
  Next Disk 列已選好），按 Enter／左右換片就回遊戲，不用右Ctrl、
  不彈第二個小窗；Esc 關掉是不換片繼續（遊戲還在等的話過一會會再打開）。
  自己想換片時按 **Ctrl+Tab → DISK**。只顯示文字等按鍵的提示偵測不到，
  那時自己按 Ctrl+Tab 到 DISK 頁。掛載小窗預設縮小常駐、不展開（F2 可選啟動時展開，
  暫停／重啟／停機在那；GUI 字型載入失敗時換片提示才會回到小窗／右邊條）。
- 可選 HDD：`.hdf` 放 `GAME\<代號>\` 自動掛 `--hdd1`（第二顆 `--hdd2`），
  或在 `Info\<代號>.ini` 寫 `Hdd=檔名.hdf`。
- MiSTer / DE10 的 X68000 `.hdf` 是 **SASI** headerless raw：預設測試
  路徑為原版 X68000 10MHz（`Machine=x68000`），ROM 只需原版 IPL +
  CGROM，**不要求 SCSI ROM**；256-byte sector，大小須恰為
  10,441,728 / 20,748,288 / 41,496,576 bytes。不用上傳大檔，
  直接在本機放 `GAME\<代號>\` 測試。
- SUPER/XVI 的 `.hdf` 是 SCSI 512-byte sector raw，需對應 IPL + SCSI ROM
  + CGROM；不要拿 MiSTer SASI `.hdf` 配 SUPER/XVI。
- `.hds`（SCSI）與 `.hdi`（PC-98）目前不直接支援，啟動器會警告且不誤掛。
- SCSI CD-ROM 只有 SUPER/XVI：ISO/CUE/CCD、CDDA、右Ctrl+3 換片；
  啟動器已預留 `--cdrom` 與 Info `Cdrom=`，但尚未實測。原版 SASI
  機型不掛 CD，本次 SASI HDF 不需 SCSI/CD。
- 10MB 滑鼠遊戲測試：`GAME\<代號>\` 只放 10,441,728 bytes 的 `.hdf`，
  Info 設 `Machine=x68000`、`Hdd=檔名.hdf`（有軟碟共存時加 `Disks=none`
  做純 HDD 測試）；詳情確認 HDD1、指令只有 `--hdd1`，進遊戲後
  **右Ctrl+M** 捕捉滑鼠。檔案上傳後再驗實際內容。

## 惡魔城（DRACULA_X68K）操作

- 方向：移動 / 蹲 / 上樓梯；上 + 鞭 = 副武器
- 兩按鈕：鞭與跳（**A/Z 與 B/X 哪個是鞭待實機確認**——原版手冊未查到
  明確對應，PS 版 trigger flip 顯示兩者可互換；實機一按便知，
  若不順手在遊戲內選 trigger flip 或回報我改對應）
- 鍵盤與搖桿都支援，不支援滑鼠
- 存檔需空白 user disk 或硬碟安裝；只玩不存可跳過

## 惡魔城 MIDI 一開始選擇（重要）

開機後出現音源選擇畫面（載入加速 F2 下拉：關／自動 Warp／開機 Warp（惡魔城預設）／Tab 手動按住快進；加速期間音訊/MIDI 靜音）：

```
1. X68000 Sound                  ← 內建 FM（YM2151）
2. MT-32 CM-32L CM-64 Sound      ← LA 音源
3. SC-55 SC-33 CM-300 CM-500 Sound ← GS 音源 ★ SC-8850 選這個
```

- **選 3**：GS 編曲，SC-8850 原生正確（SC-55 map）。
- **選 2**：LA 編曲。F2 `MidiMode=mt32`（內建 Munt，自備
  `MT32_CONTROL.ROM`+`MT32_PCM.ROM` 放 `engines\roms\mt32\`）時選這個，
  原生 MT-32 音色；external 時選 2 只是 SC-8850 近似。
- 選 1：FM，不經 MIDI，SC-8850 不會響（驗證 MIDI 時不要選錯）。
- 隱藏 GM：音源選單按住 **F11（XF1）再按 G** 啟用 GM 編曲（或 殼選單 CHEAT 頁 Send XF1）。
- 前提（external）：啟動指令含 `--midi external --midi-device "USB MIDI"`；
  mt32 時為 `--midi mt32 --mt32-roms engines\roms\mt32`，缺 ROM 不啟動
  （RetroX68K 啟動器預設已帶），log 應印
  `External MIDI output: <裝置名>`；找不到裝置會明說可用清單，
  不會偷退內建音色——若選 3 後 SC-8850 沒聲，先看 log 這行。
- 機型用原速 10MHz（X68000 / SUPER，或 XVI 的 `--cpu-mode low`），
  太快音樂 tempo 會跑掉。啟動器 F2 機型預設 x68000（10MHz）正確。

## 準備清單（實機前）

1. `engines\neetan.exe` + `SDL3.dll`（build-engine.bat 或 GitHub workflow）
2. 自備 X68000 ROM 放 `engines\roms\x68k\`
3. 惡魔城 Disk1/2 放 `GAME\DRACULA_X68K\`（檔名排序 Disk1 在前；
   兩片同時掛 FDD1/FDD2，不需換片、不需 HDD）
4. SC-8850 USB-MIDI 接好開機，Xbox 手把先接上再啟動
5. RetroX68K.exe → Enter → 音源選單選 **3** → SC-8850 出聲即驗收

## 虛擬日文鍵盤（2026-12-14 引擎邊條完成，未實機驗證）

- F2 勾選「虛擬日文鍵盤」全域預設（預設關，不是每個遊戲都需要），
  或 `Info\<代號>.ini` 寫 `VirtualKeyboard=on|off` 逐款覆寫；
  launcher 傳 `--virtual-keyboard on|off` 給引擎。
- 開啟時金手指停用（X68K 目前無金手指；Ctrl+Tab 是殼選單、F11 是
  guest XF1、F12 是 XF2）。Alt+Enter／右Ctrl+Enter 全螢幕保留。
- 邊條啟動當下就存在（開機組合鍵可點），**非模態**：遊戲不暫停、
  實體鍵盤與手把照常。右Ctrl+K 顯示/隱藏，隱藏時放開所有黏住的鍵
  （鎖定鍵 host 高亮保留，不假裝 guest LED 同步）。
- 全螢幕 1920x1080：左右黑邊各 240px，遊戲 1440x1080 不被遮；
  左邊 XF1-XF5（較大列）→OPT.1/2→BREAK/HELP/COPY/UNDO/CLR，
  右邊 HOME/INS/DEL/ROLLup/ROLLdn/全角/ひらがな/かな/ローマ字/
  コード入力/記号入力/登録（標籤 ASCII：ZEN/HIRA/KANA/ROMAJI/
  CODE/KIGOU/TOUROKU）。視窗 4:3 無側邊空間時改底部兩列抽屜
  overlay（會遮住畫面底部約 88px；全螢幕才有真邊條）。
- 操作：一般鍵按下即送、放開即放（XF 可按住跳/劍），短點保底
  100ms 自按下起算；OPT.1/2 點一下黏住、再點放開；鎖定鍵點按
  切換 host 高亮。邊條點擊不轉發 guest 滑鼠；邊條顯示時相對滑鼠
  捕捉暫停、OS 游標顯示，隱藏時還原捕捉。邊條顯示中按右Ctrl+M
  可重新捕捉給 guest 滑鼠遊戲，此時邊條點不到，右Ctrl+K 隱藏再
  顯示會再次暫停捕捉。
- 未驗：真 Windows 全螢幕手感與縮放（DPI）、SC-8850 實機、
  惡魔城開機選單 XF1+G 隱藏 GM 組合、GUI 字型缺失時邊條不顯示
  （log 會明說）。軟重置 Ctrl+OPT.1+DEL 刻意不做邊條按鈕。


## CAPCOM 6／MD 6 鍵手把（Joypad=capcom6 快打旋風II'；md6 餓狼傳說 Special）

capcom6 佈局：拳 X/Y/RB、腳 A/B/RT，LT=中拳複本；協定 CPSF-MD，遊戲內 CON1 MODE 選 CPSF-MD。

Info 寫 `Joypad=md6` 時，引擎在兩個 PPI 埠都模擬 Mega Drive 6 鍵
手把（チェルノブ轉接器配線）：PPI port C bit4/bit5 驅動 SELECT，
分頁讀 A/B/C/X/Y/Z + START/MODE，含 page4/page6 識別簽名與
約 1ms 閒置計數重置。Xbox 對應：A/B/C/X/Y/Z = A/B/X/Y/LB/RB 鍵，
START=Start、MODE=Back。預設 `2button` 一般兩鍵不變；
只有支援 6 鍵的遊戲才開 md6，一般遊戲開了會看到多工分頁。
餓狼弱/強拳腳與快打弱/中/強拳腳實際落在哪幾顆 MD 鍵，待實機進 CONFIG 確認，不先猜。快打原版官方 CPS 轉接器協定未實作，走的是非公式チェルノブ支援。

## 四款 SASI HDF（2026-12-14 入庫）

| 代號 | 媒體 | 操作 | 音源 |
|---|---|---|---|
| ABURNER2_X68K | 10MB SASI HDF，純 HDD 開機 | **滑鼠類比**（啟動自動捕捉，左鍵射擊）；數位搖桿/鍵盤不能移動 | FM+ADPCM，MidiMode=off |
| BUBBLE_BOBBLE_X68K | 10MB SASI HDF，純 HDD 開機 | 雙手把 1P/2P；虛擬鍵盤開（OPT.1 隱藏模式） | FM+ADPCM，MidiMode=off |
| GAROU_SP_X68K | 20MB SASI HDF，純 HDD 開機 | MD 6 鍵（Joypad=md6）+ 雙手把 VS | SC-55 MIDI external，遊戲內選 SC-55 |
| SF2CE_X68K | 10MB SASI HDF，純 HDD 開機 | MD 6 鍵（Joypad=md6）+ 雙手把 VS | GM Level 1 MIDI external，遊戲內選 MIDI |

## 滑鼠遊戲（After Burner II）

After Burner II 只能用滑鼠（或 Cyber Stick）移動，數位搖桿與鍵盤
按了沒反應是原版設計。Info `MouseCapture=on`（啟動器對
ABURNER2_X68K／AFTERBURNER2_X68K 也有內建預設，舊 Info 不必改）
會傳 `--mouse-capture on`，引擎一進遊戲就自動捕捉相對滑鼠：
移動滑鼠控制自機、左鍵射擊。**Xbox 左搖桿與 Thrustmaster
飛行搖桿也可飛**（偏轉合成滑鼠速度，拉桿爬升；A/RT 或飛行
搖桿扳機＝左鍵機銃，B/RB/LT 或握把鍵＝右鍵，詳見
AFTERBURNER_ANALOG_STICK.md）。右Ctrl+M 釋放，再按一次或點遊戲
畫面重新捕捉（捕捉用的那一下點擊不會射擊）；Alt+Tab 回來自動
再捕捉，除非剛用右Ctrl+M 主動釋放。其他遊戲啟動器一律傳
`--mouse-capture off`，不會被滑鼠綁住；任何遊戲都可在 Info 寫
`MouseCapture=on|off`（別名 `Mouse=`）逐款改。

四款都是原版 x68000 10MHz（SASI），不要選 SUPER/XVI。
首次開機停在 IPL MENU 時方向鍵選 Human68k + Return。
HDF 先備份、用複本掛載（write-through）。
