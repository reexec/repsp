# 작업 로그: ATRAC3plus GUID와 BGM 경로 함수 (issue #89)

* 이슈: [#89](https://github.com/reexec/repsp/issues/89) (소비자 요구: [reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3))
* 설계: [20261215-i089-atrac3plus-guid.md](../design/20261215-i089-atrac3plus-guid.md)
* 작업 지시: [20261215-i089-atrac3plus-guid.md](../work-orders/20261215-i089-atrac3plus-guid.md)
* 브랜치: `i88-utility-dialog-type`(#88에서 이어 감)

---

## 1. 원인 측정

* HLE 추적: 게임이 `USRDIR/AUDIO/001.AT3`를 열어 578,184바이트(파일 전체)를 4 MiB 버퍼로 읽고 `sceAtracSetDataAndGetID(buf, 0x8D288, ...)`를 불러 `0x80630006`을 받는다. 곧 BGM 스레드가 끝나고 `user_main`이 `AT3plusBGMFlag`를 영원히 기다린다.
* ISO에서 그 파일의 RIFF를 직접 읽었다: `fmt ` 52바이트, `wFormatTag` `0xFFFE`, 채널 2, 44,100 Hz, `nBlockAlign` `0x2E8`, `cbSize` 34, 하위 형식 GUID 바이트 `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`; `fact` 8바이트; `data` 578,088바이트.
* repsp 상수 `E9 23 AA BF CB 58 44 41 …`, KB의 `{BFAA23E9-58CB-4144-…}`, `atrac_probe`의 합성 GUID가 모두 같은 잘못된 값이었다.

## 2. 구현

* `kAtrac3PlusSubFormatGuid` = `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`(`{E923AABF-CB58-4471-A119-FFFA01E4CE62}`의 Microsoft `GUID` 직렬화).
* `atrac_probe`: GUID 문자열을 직렬화 규칙으로 바이트로 만드는 `SerializeGuid`(구현과 독립), 옛 바이트 순서가 `UNKNOWN_FORMAT`으로 거부되는지 검사.
* 설계 §2a: `sceAtracGetSecondBufferInfo`(출력 0, `0x80630022`; 스트리밍 핸들은 경고), `sceAtracGetNextDecodePosition`(들리는 위치, 끝이면 `0x80630024`). probe에 두 함수 검사.
* `docs/kb/atrac3plus.md` 정정과 두 함수 설명, `ARCHITECTURE.md`의 `sceAtrac3plus` 11 → 13개.

## 3. 소비자 측정 (헤드리스 3600 vblank)

| 단계 | 결과 |
|---|---|
| GUID만 고침 | `SetDataAndGetID` 성공(핸들 1개) → (a) `sceAtracGetSecondBufferInfo`에서 정지, 표시 1,756 |
| 두 함수 더함 | 정지 없음. (e) vblank 한도, 종료 코드 0, **표시 3,340**. BGM: `sceAtracDecodeData` 573회, `sceAudioOutputPannedBlocking` 573회(무음 디코더), `GetNextDecodePosition` 573회, `SetLoopNum` 1회. 배경 동영상 `BGA/001.PMF` 재생. `user_main`과 `at3 thread 0` 모두 실행 중 |

* 인트로 동영상(`ENSIDE`, `STUDIO9`, `FREEVOLT`) 뒤 타이틀 화면 단계(배경 동영상 + BGM)가 매 vblank에 가깝게 갱신되며 돈다. 입력 없이 기다리는 상태로 **추정**한다(화면 확인은 하지 않았다).
* 다음 측정은 입력 스크립트(`--input-script`)로 타이틀 화면 다음으로 넘어가는 것이다(**제안**).

## 4. 검증

* `atrac_probe` 8/8(새 GUID로 열림, 옛 바이트 순서 거부, 두 새 함수).
* 빌드·CTest는 §5.

## 5. 빌드

* **Win64 Debug / Release**: repsp 코드 경고 0, CTest **26/26**(각각).
* **소비자(로컬 repsp, Release)**: 생성 코드 포함 CTest **40/40**.
* Linux x64는 CI.

---

# Work Log: ATRAC3plus GUID and BGM-path functions (issue #89)

* Issue: [#89](https://github.com/reexec/repsp/issues/89) (consumer request: [reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3))
* Design: [20261215-i089-atrac3plus-guid.md](../design/20261215-i089-atrac3plus-guid.md)
* Work order: [20261215-i089-atrac3plus-guid.md](../work-orders/20261215-i089-atrac3plus-guid.md)
* Branch: `i88-utility-dialog-type` (continued from #88)

---

## 1. Measuring the cause

* HLE trace: the game opens `USRDIR/AUDIO/001.AT3`, reads all 578,184 bytes into a 4 MiB buffer, and calls `sceAtracSetDataAndGetID(buf, 0x8D288, ...)`, which returns `0x80630006`. The BGM thread then ends, and `user_main` waits on `AT3plusBGMFlag` forever.
* The file's RIFF, read directly from the ISO:
  * `fmt ` 52 bytes: `wFormatTag` `0xFFFE`, 2 channels, 44,100 Hz, `nBlockAlign` `0x2E8`, `cbSize` 34, subformat GUID bytes `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`;
  * `fact` 8 bytes;
  * `data` 578,088 bytes.
* The repsp constant (`E9 23 AA BF CB 58 44 41 ...`), the KB's `{BFAA23E9-58CB-4144-...}` and `atrac_probe`'s synthetic GUID all carried the same wrong value.

## 2. Implementation

* `kAtrac3PlusSubFormatGuid` = `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`, the Microsoft `GUID` serialization of `{E923AABF-CB58-4471-A119-FFFA01E4CE62}`.
* `atrac_probe`:
  * `SerializeGuid` turns a GUID string into bytes by the serialization rule, independently of the implementation;
  * the old byte order is checked to be rejected with `UNKNOWN_FORMAT`.
* Design §2a, with probe checks for both functions:
  * `sceAtracGetSecondBufferInfo`: zeroed outputs, `0x80630022`; warns for streamed handles;
  * `sceAtracGetNextDecodePosition`: the audible position, or `0x80630024` at the end.
* `docs/kb/atrac3plus.md`: corrected, with both functions described. `ARCHITECTURE.md`: `sceAtrac3plus` 11 → 13.

## 3. Consumer measurement (headless, 3,600 vblanks)

| Step | Result |
|---|---|
| GUID fix only | `SetDataAndGetID` succeeds (1 handle) → stops on (a) `sceAtracGetSecondBufferInfo`; 1,756 frames |
| Both functions added | No stop: (e) vblank limit, exit code 0, **3,340 frames**. BGM: `sceAtracDecodeData` 573 times, `sceAudioOutputPannedBlocking` 573 (silent decoder), `GetNextDecodePosition` 573, `SetLoopNum` once. Background video `BGA/001.PMF` plays. `user_main` and `at3 thread 0` are both running |

* After the intro videos (`ENSIDE`, `STUDIO9`, `FREEVOLT`), the title-screen stage (background video plus BGM) runs, updating close to every vblank. It is **inferred** to be waiting for input; the screen itself was not checked.
* The next measurement is to get past the title screen with an input script (`--input-script`) (**proposed**).

## 4. Verification

* `atrac_probe` 8/8: the new GUID opens, the old byte order is rejected, and both new functions are checked.
* Builds and CTest are in §5.

## 5. Builds

* **Win64 Debug / Release**: zero warnings in repsp code; CTest **26/26** each.
* **Consumer (local repsp, Release)**: CTest **40/40** with generated code.
* Linux x64 in CI.
