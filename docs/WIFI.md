# Wi-Fi (RTL8821CU / RTL8811CU)

## Works
* Detection of the USB adapter IDs, switching "driver CD" sticks (0bda:1a2b) to Wi-Fi mode, reading the chip registers.
* `tkwifi status`, saved networks (`tkwifi add|list|forget`), "Wi-Fi status" in Settings -> Network.

## Does not work yet
No scanning, no connecting. Not tested on real hardware (QEMU has no Wi-Fi device).

## Remaining steps
1. Chip power-on sequence, efuse (MAC address), firmware download (`rtw88/rtw8821c_fw.bin` from linux-firmware).
2. MAC, baseband and RF initialisation tables, channel switching.
3. Bulk TX/RX with the Realtek descriptors.
4. 802.11 scan, authentication, association.
5. WPA2: 4-way handshake and CCMP.

## Source to port from
Use Linux's in-tree `rtw88` driver (dual GPL-2.0 / BSD-3-Clause, so it can be used under BSD terms in this MIT project).
`brektrou/rtl8821CU` is GPL-2.0 only and depends on the Linux wireless stack; no code from it is included here.
