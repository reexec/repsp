# `scePsmfPlayer` HLE 계약

PSP 펌웨어의 동영상 재생 라이브러리 `scePsmfPlayer`(디스크의 `LIBPSMFPLAYER.PRX`, 하위 `PSMF.PRX`)를 repsp가 HLE로 어떻게 대신하는지 정리한다. 이 라이브러리는 공개 헤더(PSPSDK)에 없다. 함수 이름은 NID의 SHA-1로 **확인됨**이지만, 인자 배치·상태 값·반환 코드는 공개 출처가 없어 첫 소비자([reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3))의 호출 지점(lift된 코드가 인자를 채우고 반환값을 비교하는 방식)에서 측정했다. 그래서 그 값들은 **추정**이다. 구현: `src/hle/mpeg/psmf_player.cpp`, 검증: `psmf_player_probe`.

## 1. 흐름

```mermaid
sequenceDiagram
    participant T as title thread
    participant P as scePsmfPlayer HLE
    participant V as Vfs (folder or ISO image)
    participant D as AvcDecoder (blank or plugin)
    T->>P: Create(player, {buffer, size, priority})
    T->>P: ConfigPlayer(0, loop?) / ConfigPlayer(1, 3)
    T->>P: SetPsmf(player, "disc0:/...PMF")
    P->>V: ResolveNode, read header pack
    T->>P: GetPsmfInfo / Start(player, params, 0)
    loop every vblank (title's movie thread)
        T->>P: GetCurrentStatus / Update
        P->>V: read 2048-byte packs on demand
        P->>D: decode AUs whose PTS <= playback clock
        T->>P: GetVideoData(player, {stride, buffer})
    end
    T->>P: Stop / ReleasePsmf / Delete
```

## 2. 함수별 계약

| 함수 (NID) | 인자 | HLE 동작 | 근거 |
|---|---|---|---|
| `Create` (`0x235D8787`) | `player`(4바이트 칸), `data` = { 버퍼 주소, 버퍼 크기, 스레드 우선순위 } | 핸들을 `*player`에 쓴다. 0 | **추정**: 소비자가 3 MiB 버퍼와 `sceKernelGetThreadCurrentPriority` 값을 넘긴다 |
| `ConfigPlayer` (`0x1E57A8E7`) | `key`, `value` | key 0: 0 = 반복, 1 = 한 번(로 봄). key 1: 픽셀 형식(`kAvcPixelFormat*`) | **추정**: 소비자는 key 0에 0/1, key 1에 3을 쓴다 |
| `SetPsmf` (`0x3D6D25A9`) | 경로 문자열 | `Vfs::ResolveNode`로 열고 PSMF 헤더(#13 파서)를 읽는다. 상태 2 | 경로 형식은 **확인됨**(`disc0:/PSP_GAME/USRDIR/...PMF`) |
| `GetPsmfInfo` (`0xDF089680`) | `info` | `info`+0 = `last_pts - first_pts`(90 kHz). 다른 칸은 쓰지 않는다 | **추정**: 소비자는 +0만 읽고 90000으로 나눈 뒤 60을 곱한다 |
| `Start` (`0x95A84EE5`) | `params`(6워드), `init_pts` | `params`+4를 영상 스트림 번호로 읽는다. 재생 시계 시작, 상태 4 | **추정**: 소비자는 (14, 0, 1, 0, 0, 1)을 넘긴다 |
| `Update` (`0xA0B8CA55`) | — | PTS가 재생 시계 이하인 AU를 디코딩(호출당 최대 4개, 뒤처지면 시계를 늦춘다). 끝에서 반복이면 처음으로 | — |
| `GetVideoData` (`0x46F61F8B`) | `video` = { 프레임 폭(stride), 표시 버퍼, … } | 첫 프레임 전 `0x8061600C`, 뒤에는 마지막 프레임을 복사하고 0 | **추정**: 소비자는 `0x8061600C`이면 다시 부른다 |
| `GetCurrentStatus` (`0xF8EF08A6`) | — | 2(멈춤) 또는 4(재생 중) | **추정**: 소비자는 4를 재생 중, 2를 끝낼 수 있음으로 비교한다 |
| `ChangePlayMode` (`0xA3D81169`) | `mode`, `speed` | 3: 시계 멈춤, 0: 재개 | **추정**: 소비자는 (0, 1)과 (3, 1)을 쓴다 |
| `Stop` (`0x1078C008`) / `ReleasePsmf` (`0xE792CD94`) / `Delete` (`0x9B71A274`) | — | 상태 2 / 파일 닫기 / 핸들 해제 | — |

## 3. 스트림

* PSMF 헤더는 [`psmf-mpeg.md`](psmf-mpeg.md)와 같다. 본문은 2048바이트 pack의 MPEG-2 PS이고 영상은 stream id `0xE0`+번호다.
* AU 경계는 H.264 access unit delimiter(`00 00 01 09`)다. 첫 소비자의 스트림에서는 첫 PES에만 PTS가 있고(90000), 이후 AU는 PTS 없이 이어진다. 그 스트림들의 `(last_pts - first_pts)`는 모두 3003의 정수배이므로, PTS가 없는 AU는 직전 AU + 3003(29.97 fps)으로 둔다(**확인됨**: 첫 소비자의 디스크 측정).
* 파일은 통째로 읽지 않고 pack 단위로 필요할 때 읽는다(첫 소비자의 영상은 최대 26 MB).

## 4. 미확정

* 반복이 꺼진 스트림이 끝났을 때의 상태 값. 첫 소비자는 비교하지 않는다. HLE는 마지막 프레임을 유지하고 상태 4를 둔다.
* 라이브러리 자신의 오류 코드. 알 수 없는 핸들과 열리지 않는 파일에는 일반 오류 `SCE_KERNEL_ERROR_ERROR`(`0x80020001`)를 돌려준다.
* `GetPsmfInfo`의 다른 칸, `GetVideoData`의 +8 이후 칸, 음성 스트림(`GetAudioData`는 첫 소비자가 import하지 않는다).

---

# `scePsmfPlayer` HLE contract

This document describes how repsp replaces the firmware video-playback library `scePsmfPlayer` (on discs as `LIBPSMFPLAYER.PRX`, with `PSMF.PRX` below it) with HLE.

* No public header (PSPSDK) documents the library. Its function names are **confirmed** by NID SHA-1.
* Argument layouts, status values and return codes have no public source. They were measured at the call sites of the first consumer ([reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3)), from how its lifted code fills arguments and compares results. Those values are **inferred**.
* Implementation: `src/hle/mpeg/psmf_player.cpp`. Verification: `psmf_player_probe`.

## 1. Flow

See the sequence diagram above.

## 2. Per-function contract

| Function (NID) | Arguments | HLE behaviour | Basis |
|---|---|---|---|
| `Create` (`0x235D8787`) | `player` (a 4-byte slot), `data` = { buffer address, buffer size, thread priority } | Writes a handle to `*player`; returns 0 | **Inferred**: the consumer passes a 3 MiB buffer and the `sceKernelGetThreadCurrentPriority` value |
| `ConfigPlayer` (`0x1E57A8E7`) | `key`, `value` | Key 0: 0 = loop, 1 = play once (taken as such). Key 1: pixel format (`kAvcPixelFormat*`) | **Inferred**: the consumer uses 0/1 for key 0 and 3 for key 1 |
| `SetPsmf` (`0x3D6D25A9`) | path string | Opens the file with `Vfs::ResolveNode` and reads the PSMF header (#13 parser). Status 2 | Path form **confirmed** (`disc0:/PSP_GAME/USRDIR/...PMF`) |
| `GetPsmfInfo` (`0xDF089680`) | `info` | `info`+0 = `last_pts - first_pts` (90 kHz). Writes no other field | **Inferred**: the consumer reads only +0, divides by 90000 and multiplies by 60 |
| `Start` (`0x95A84EE5`) | `params` (six words), `init_pts` | Reads `params`+4 as the video stream number, starts the playback clock. Status 4 | **Inferred**: the consumer passes (14, 0, 1, 0, 0, 1) |
| `Update` (`0xA0B8CA55`) | — | Decodes AUs whose PTS is at or below the playback clock (at most 4 per call; slows the clock when behind). At the end, rewinds if looping | — |
| `GetVideoData` (`0x46F61F8B`) | `video` = { frame width (stride), display buffer, ... } | `0x8061600C` before the first frame; afterwards copies the latest frame and returns 0 | **Inferred**: the consumer calls again on `0x8061600C` |
| `GetCurrentStatus` (`0xF8EF08A6`) | — | 2 (stopped) or 4 (playing) | **Inferred**: the consumer treats 4 as playing and 2 as ready to tear down |
| `ChangePlayMode` (`0xA3D81169`) | `mode`, `speed` | 3 freezes the clock; 0 resumes | **Inferred**: the consumer uses (0, 1) and (3, 1) |
| `Stop` (`0x1078C008`) / `ReleasePsmf` (`0xE792CD94`) / `Delete` (`0x9B71A274`) | — | Status 2 / close the file / free the handle | — |

## 3. Streams

* The PSMF header is as in [`psmf-mpeg.md`](psmf-mpeg.md). The body is an MPEG-2 PS in 2048-byte packs; video is stream id `0xE0` plus its number.
* AUs are delimited by the H.264 access unit delimiter (`00 00 01 09`).
* On the first consumer's streams:
  * Only the first PES carries a PTS (90000); later AUs follow without one.
  * `(last_pts - first_pts)` is always a multiple of 3003.
  * So an AU without a PTS gets the previous AU's PTS + 3003 (29.97 fps). **Confirmed** by measurement on the first consumer's disc.
* Files are not read whole: packs are read on demand. The first consumer's videos are up to 26 MB.

## 4. Unresolved

* The status after a non-looping stream ends. The first consumer never compares it; the HLE holds the last frame and keeps status 4.
* The library's own error codes. Unknown handles and files that fail to open get the generic `SCE_KERNEL_ERROR_ERROR` (`0x80020001`).
* Other fields:
  * `GetPsmfInfo` fields other than +0.
  * `GetVideoData` fields from +8 on.
  * Audio streams: the first consumer does not import `GetAudioData`.
