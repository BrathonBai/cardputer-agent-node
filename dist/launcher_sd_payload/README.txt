Cardputer Agent Node - SD payload for Launcher

This folder is prepared to be copied onto the root of a FAT32 SD card.

Suggested SD layout:

  /Cardputer-Agent-Node/cardputer-agent-node.bin
  /nodes/cardputer-agent/node.json

How to use with Launcher:

1. Flash Launcher to Cardputer ADV.
2. Copy the "Cardputer-Agent-Node" folder to the SD card.
3. In Launcher, open the SD browser.
4. Select "cardputer-agent-node.bin" and install it.
5. Reboot into Cardputer Agent Node.

Notes:

- The .bin file is the PlatformIO firmware build for the Cardputer node.
- The node.json file is for the node-package system inside the firmware itself.
- Default gateway host is bridge.local and port is 8766.
- Default recording limit is 6000 ms.
