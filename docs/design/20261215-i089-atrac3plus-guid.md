# 설계: ATRAC3plus 하위 형식 GUID 바로잡기 (issue #89)

소비자 요구: [reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3). #88 뒤 그 타이틀은 타이틀 화면 BGM에서 `USRDIR/AUDIO/001.AT3` 전체(578,184바이트)를 `sceAtracSetDataAndGetID`에 넘기고 `0x80630006`(`UNKNOWN_FORMAT`)을 받는다. BGM 스레드가 이벤트 플래그 `AT3plusBGMFlag`를 세우지 못하고 끝나서 `user_main`이 영원히 기다린다.

## 1. 원인 (**확인됨**)

* 그 파일의 `fmt ` 청크는 `WAVE_FORMAT_EXTENSIBLE`(`0xFFFE`, `cbSize` 34)이고, 청크 안 오프셋 24의 하위 형식 GUID 바이트는 `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`다. 이는 ATRAC3plus GUID `{E923AABF-CB58-4471-A119-FFFA01E4CE62}`를 Microsoft `GUID` 구조체 그대로(Data1 32비트, Data2·Data3 16비트를 리틀 엔디언으로, Data4 8바이트를 그대로) 직렬화한 것이다.
* repsp의 `kAtrac3PlusSubFormatGuid`는 `E9 23 AA BF CB 58 44 41 …`로, Data1~3을 빅 엔디언으로 썼고 Data3도 `4471`이 아니라 `4441`이다. `docs/kb/atrac3plus.md`도 같은 잘못된 값(`{BFAA23E9-58CB-4144-…}`)을 적었다.
* `atrac_probe`는 합성 RIFF를 같은 잘못된 바이트로 만들어서 이 오류를 잡지 못했다.

## 2. 변경

* 구현 상수를 `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`로 바꾼다. 주석에 GUID 문자열과 직렬화 규칙을 적는다.
* `atrac_probe`: 합성 파일의 GUID를 구현과 공유하지 않는 독립 상수로, 문자열 `{E923AABF-CB58-4471-A119-FFFA01E4CE62}`에서 직렬화 규칙대로 만든 바이트로 쓴다. 옛 바이트 순서는 `UNKNOWN_FORMAT`으로 거부되는지 검사한다.
* KB 정정.

### 2a. 범위 확장: 같은 BGM 경로의 함수

GUID를 고친 뒤 소비자는 곧바로 미구현 `sceAtracGetSecondBufferInfo`에서 멈췄다. 같은 BGM 경로이고 PSPSDK `pspatrac3.h`에 원형과 오류 코드가 있으므로 이 issue에서 함께 구현한다(#67/#84의 측정 반복과 같은 방식).

* `sceAtracGetSecondBufferInfo`: 두 번째 버퍼는 구현하지 않는다. 출력 0, `PSP_ATRAC_ERROR_NONEED_SECOND_BUFFER`(`0x80630022`). 스트리밍 핸들의 실제 답은 **미확정**이라 경고를 남긴다.
* `sceAtracGetNextDecodePosition`: 다음에 낼 들리는 샘플 위치, 끝이면 `PSP_ATRAC_ERROR_ALLDATA_WAS_DECODED`(`0x80630024`)(**추정**).

## 3. 검증

1. `atrac_probe` 통과(새 GUID로 열림, 옛 바이트 순서는 거부). 기존 probe 전부 통과.
2. Win64 Debug/Release에서 repsp 코드 경고 0, Linux는 CI.
3. 소비자: `sceAtracSetDataAndGetID`가 핸들을 돌려주고 다음 정지 지점을 보고한다.

---

# Design: fix the ATRAC3plus subformat GUID (issue #89)

Consumer need: [reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3). After #88, at its title-screen BGM the title passes the whole of `USRDIR/AUDIO/001.AT3` (578,184 bytes) to `sceAtracSetDataAndGetID` and gets `0x80630006` (`UNKNOWN_FORMAT`). Its BGM thread ends without setting the event flag `AT3plusBGMFlag`, so `user_main` waits forever.

## 1. Cause (**confirmed**)

* The file's `fmt ` chunk is `WAVE_FORMAT_EXTENSIBLE` (`0xFFFE`, `cbSize` 34). The subformat GUID at chunk offset 24 is the bytes `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`.
* That is the ATRAC3plus GUID `{E923AABF-CB58-4471-A119-FFFA01E4CE62}` serialized as a Microsoft `GUID` struct: Data1 (32-bit) and Data2/Data3 (16-bit) little-endian, Data4's 8 bytes as-is.
* repsp's `kAtrac3PlusSubFormatGuid` is `E9 23 AA BF CB 58 44 41 ...`. It writes Data1–3 big-endian, and its Data3 is `4441` instead of `4471`. `docs/kb/atrac3plus.md` records the same wrong value (`{BFAA23E9-58CB-4144-...}`).
* `atrac_probe` built its synthetic RIFF from the same wrong bytes, so it never caught the error.

## 2. Changes

* The implementation constant becomes `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`. A comment gives the GUID string and the serialization rule.
* `atrac_probe`:
  * the synthetic file's GUID is a constant independent of the implementation, built from the string `{E923AABF-CB58-4471-A119-FFFA01E4CE62}` by the serialization rule;
  * the old byte order is checked to be rejected with `UNKNOWN_FORMAT`.
* The KB is corrected.

### 2a. Scope extension: functions on the same BGM path

Once the GUID was fixed, the consumer immediately stopped on the unimplemented `sceAtracGetSecondBufferInfo`. It is on the same BGM path, and PSPSDK `pspatrac3.h` gives its prototype and error codes, so it is implemented in this issue, in the measurement loop of #67/#84.

* `sceAtracGetSecondBufferInfo`: second buffers are not implemented. Both outputs are 0 and the result is `PSP_ATRAC_ERROR_NONEED_SECOND_BUFFER` (`0x80630022`). The real answer for streamed handles is **unresolved**, so a warning is logged.
* `sceAtracGetNextDecodePosition`: the next audible sample position to output, or `PSP_ATRAC_ERROR_ALLDATA_WAS_DECODED` (`0x80630024`) at the end (**inferred**).

## 3. Verification

1. `atrac_probe` passes: the new GUID opens and the old byte order is rejected. All existing probes pass.
2. Win64 Debug/Release with zero warnings in repsp code; Linux in CI.
3. Consumer: `sceAtracSetDataAndGetID` returns a handle, and the next stopping point is reported.
