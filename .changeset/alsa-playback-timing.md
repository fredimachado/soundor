---
'@soundor/vst3-host': patch
---

Request desktop real-time priority when Linux denies direct scheduling. Wait for whole ALSA blocks and use the remaining playback capacity after an underrun.
