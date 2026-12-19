# RetroX68K EMU

這是**模擬器**（以 neetandev/neetan fork 為引擎的選單介面），不是 recomp；RetroDOS 才是 recomp。感謝 neetandev。本程式不含 ROM 或遊戲，全部自備。

## 放檔案

最簡單：把舊版 RetroX68K 整個目錄、遊戲 zip，或磁碟檔直接拖進主視窗，就會自動匯入（只複製，不刪原檔；紀錄在 `Aux\aux-log.txt`）。按 F1 有輔助說明；還沒有任何遊戲時，啟動會直接打開輔助視窗。匯入需要 Python（找不到時會提示）。

也可以自己放：

- 遊戲：`GAME\<代號>\`（軟碟 `.dim/.xdf/.hdm/.d88` 或 `.hdf` 硬碟映像）
- BIOS：`engines\roms\x68k\`（IPL + CGROM）
- MT-32 ROM：`engines\roms\mt32\`
- 標題／封面：`Info\<代號>.ini` / `Info\<代號>.jpg`（可選）

## 操作

- 選單：↑↓ 選擇、Enter 啟動、F1 輔助、F2 設定、F3 語言、F4 說明、F5 重新掃描、Esc 離開
- 遊戲中：手把方向 + A/B（鍵盤方向鍵 + Z/X）；Alt+Enter 全螢幕
- 換片：小窗／右邊條按「下一片」「退片」，「—」縮小；需換片時自動跳出
  （只顯示文字等按鍵的提示偵測不到，請點工作列叫回小窗）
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
