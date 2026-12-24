# RecompBOX (CHT)

真 recomp launcher：PC-98、X68000 recomp、DOS 真 lift。
Bring your own game files; MIDI out to SC-8850 / MT-32.
中文遊戲保存，輔助匯入自有檔案。

recomp 歸 recomp：原生 lift 執行，映像匯入解出檔案快速進入，
不掛磁碟機、不用 DOSBox 攔截。模擬在 RetroDOS，不在這裡。
只放 code/text，無遊戲/ROM/exe。

## 用法

- F1 輔助拖入遊戲檔案/映像，自動匯入，只複製不刪除；
  不支援明講並留 log。MT-32/字型 ROM 自備放 `engines\rom\`。
- 選單 Enter 啟動，F2 設定、F3 語言、F4 說明、F5 重新掃描。
- 遊戲內 Ctrl+Tab：VIDEO/SOUND/CONTROL，LANGUAGE 需要時才出現，
  不設 DISK。寬螢幕引擎真展開或咖啡邊，不拉寬。
- FM 預設；MIDI 在殼指定裝置才輸出，MT-32 缺 ROM 退回不卡住。
- 目錄分平台不攤平：`GAME\pc98\`、`GAME\x68k\`、`GAME\dos\`。

## 支援 15 款

PC-98 13 款（完整流程未驗證）、Bubble Bobble 可玩 2P、
Lotus III 進選單 MT-32 通、自己開車未通標未完。
清單見 `gamedb-recompbox.json`。

## 致敬

- karmasugar/rusty-bin（MIT）：PC-98 lift。https://github.com/karmasugar/rusty-bin
- sp00nznet/neogeorecomp（MIT）：m68krecomp。https://github.com/sp00nznet/neogeorecomp
- duduke（GPL-3.0）：寬版展開只學概念。https://github.com/duduke/AfterBurner2-Recomp
- mr-finster（MIT）：殼配色只學視覺。https://github.com/mr-finster/vf2-recomp

遊戲是原作者的，我們只做殼和保存流程。
