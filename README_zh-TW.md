# RetroX68K EMU

這是**模擬器**（neetandev/neetan fork 套皮 UI），不是 recomp；RetroDOS 才是 recomp。感謝 neetandev。本程式不含 ROM 或遊戲，全部自備。

## 放檔案

- 遊戲：`GAME\<代號>\`（軟碟 `.dim/.xdf/.hdm/.d88` 或 `.hdf` 硬碟映像）
- BIOS：`engines\roms\x68k\`（IPL + CGROM）
- MT-32 ROM：`engines\roms\mt32\`
- 標題／封面：`Info\<代號>.ini` / `Info\<代號>.jpg`（可選）

## 操作

- 選單：↑↓ 選擇、Enter 啟動、F1 說明、F2 設定、F3 語言、F5 重新掃描、Esc 離開
- 遊戲中：手把方向 + A/B（鍵盤方向鍵 + Z/X）；Alt+Enter 全螢幕
- 遊戲中 **Ctrl+Tab** 開殼選單（英文 VIDEO／SOUND／CONTROL／DISK／CHEAT，上下選、左右調、Ctrl+Tab／Esc 關，手把方向／肩鍵也可）：影像即時調（CRT／縮放／掃描線／曲率／遮罩／輝光／暗角／全螢幕，永久預設仍在啟動器 F2）；聲音音量／靜音與控制（死區／A-B 交換／鍵盤 fallback／滑鼠捕捉）即時生效並存 `engines\retrox68k-shell.ini`；CONTROL 有搖桿與按鍵對應表；DISK 看 FD1／FD2 目前片與下一片，Next Disk／Eject 換片退片；CHEAT 目前無內建金手指，有 Quick Save／Load、送 XF1、Hard Reset。**F11** 是遊戲 XF1 鍵（惡魔城音源選單 XF1+G 隱藏 GM 按住 F11 再按 G）
- 換片：需換片時 殼自動打開到 DISK 頁，按 Next Disk 就回遊戲，不再彈第二個小窗（只顯示文字等按鍵的提示偵測不到，請自己按 Ctrl+Tab 到 DISK 頁）。掛載小窗預設縮小常駐、不展開（F2 可選啟動時展開，暫停／重啟／停機在那）
- F2 第一列建議檔位只有兩段：高畫質／高效率（預設高效率，開機最快），切換整組套用，下方列可微調（微調後顯示自訂）
  - 高畫質：CRT 全開＋開機加速，真實磁碟／MIDI timing（快電腦；直接 mapping 若讓 SC-8850 溢位，切這段就恢復）
  - 高效率：原圖（CRT 關）＋自動 Warp＋直接 mapping（黑畫面／載入快進，開機最快，低速電腦建議）
  - 兩段遊戲邏輯與速度相同，只差後處理與載入快進力道；個別遊戲 Info 設定仍優先
- 惡魔城音源：3 = SC-8850、2 = MT-32
- MIDI 與濾鏡在 F2 設定

## 建置

- 啟動器：`./build.sh`（或 Windows 上 `build.bat`）→ `RetroX68K.exe`
- 引擎：`build-engine.bat` → `engines\neetan.exe` + `engines\SDL3.dll`

更新只換 `RetroX68K.exe` 與 `engines\neetan.exe`；`GAME\`、`Info\`、
`RetroX68K.ini`、`saves\`、`engines\roms\` 是使用者資料，不覆蓋。
