# 작업 로그: `sceUtility` 대화상자 종류 공유 (issue #88)

* 이슈: [#88](https://github.com/reexec/repsp/issues/88) (소비자 요구: [reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3))
* 설계: [20261215-i088-utility-dialog-type.md](../design/20261215-i088-utility-dialog-type.md)
* 작업 지시: [20261215-i088-utility-dialog-type.md](../work-orders/20261215-i088-utility-dialog-type.md)
* 브랜치: `i88-utility-dialog-type`(main `1f4b1b7`에서)

---

## 1. 원인 측정

* HLE 추적: 대화상자 뒤 각 저장은 정상 순환한다(INIT 1 → VISIBLE 2 → `Update` → QUIT 3 → `ShutdownStart` → FINISHED 4 → NONE 0). 저장 중에 다시 부른 `SavedataInitStart`는 `0x80110001`(busy)을 받는다.
* 저장 요청 경로: 저장 데이터 복사 함수(`Size:%d` 출력)는 vtable로 불린다. 소비자 생성 코드에 임시 출력을 넣어 호출자를 거슬러 올라갔다(빌드 산출물만 바꿨고 원본으로 되돌렸다). 저장 요청 함수 → 장면 갱신 함수로 이어진다.
* 장면 갱신 함수는 매 프레임 `sceUtilityMsgDialogGetStatus`를 부르고 `< 5`(부호 없음)로 분기한다. 1·2·3·4는 진행, **0**이면 자기 MsgDialog 파라미터 사본의 `base.result`(+28), `mode`(+52), `buttonPressed`(+576)를 읽어 "텍스트 + yes"면 저장을 요청한다. `0x80110381`/`0x80110383`(오류 모드)도 여기서 처리한다.
* 결론: repsp가 세이브 유틸리티가 끝난 뒤에도 `MsgDialogGetStatus`에 0을 돌려줘서 같은 yes가 매 프레임 처리됐다.

## 2. 구현

* `UtilityState::last_type`: `InitStart`에 성공한 종류를 기록하고 끝나도 유지한다. `Shutdown`에서 지운다.
* `GetStatusForTypeLocked(type)`: 자기 종류가 활성이면 기존 전이. 아니면 다른 종류가 활성이거나 마지막이었을 때 `kSceUtilityErrorInvalidStatus`(`0x80110001`, **추정**), 그 밖에는 0.
* `docs/kb/utility.md` §1에 "현재 종류 공유"를 더했다.
* #86 작업 로그의 `.PMF` 개수를 정정했다(1,803개 → 337개, 5.8 GB → 1,412,313,088바이트).

## 3. 소비자 측정 (헤드리스)

| 실행 | 결과 |
|---|---|
| 1800 vblank | AUTOSAVE **1회**(기록 819,208바이트) 뒤 SIZES 1회. 동영상 `ENSIDE` → `STUDIO9` → `FREEVOLT`. 표시 1,516. (변경 전: AUTOSAVE 189회, 표시 1,074) |
| 3600 vblank | 위에 이어 `BGA/001.PMF` 시작. 표시 1,756(뒤쪽에서 거의 늘지 않음) |

### 다음 정지 지점 (이 issue 밖)

* `user_main`이 이벤트 플래그 `AT3plusBGMFlag`를 기다리고, 플래그를 세울 `at3 thread 0`은 이미 끝났다.
* 원인: 게임이 `USRDIR/AUDIO/001.AT3` 전체(578,184바이트)를 읽어 `sceAtracSetDataAndGetID`에 넘기는데, repsp가 `0x80630006`(`UNKNOWN_FORMAT`)을 돌려준다. 파일의 `fmt ` 청크는 `WAVE_FORMAT_EXTENSIBLE`(`0xFFFE`)이고 하위 형식 GUID 바이트는 `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`(ATRAC3plus `{E923AABF-CB58-4471-A119-FFFA01E4CE62}`의 직렬화 형식)다. repsp의 `kAtrac3PlusSubFormatGuid`는 `E9 23 AA BF CB 58 44 41 …`로 바이트 순서와 세 번째 필드가 다르다. 별도 issue로 넘긴다(**제안**).

### 관찰

* 동영상 사이에 게임이 이미 삭제한 플레이어에 `scePsmfPlayerGetCurrentStatus`를 부른다(1800 vblank에 298회). HLE는 일반 오류를 돌려주고 매번 경고를 남긴다. 게임은 이를 "재생 중 아님"으로 처리한다. 로그 양을 줄이는 일은 후속 과제다.

## 4. 검증

* `utility_probe`: 새 상태에서 두 `GetStatus` 모두 0, 세이브 순환 뒤 `MsgDialogGetStatus` = `0x80110001`·`SavedataGetStatus` = 0, MsgDialog 순환 뒤 반대. 기존 검사 전부 통과.
* 빌드·CTest는 §5.

## 5. 빌드

* **Win64 Debug / Release**: repsp 코드 경고 0, CTest **26/26**(각각).
* **소비자(로컬 repsp, Release)**: 생성 코드 포함 CTest **40/40**.
* Linux x64는 CI.

---

# Work Log: shared `sceUtility` dialog type (issue #88)

* Issue: [#88](https://github.com/reexec/repsp/issues/88) (consumer request: [reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3))
* Design: [20261215-i088-utility-dialog-type.md](../design/20261215-i088-utility-dialog-type.md)
* Work order: [20261215-i088-utility-dialog-type.md](../work-orders/20261215-i088-utility-dialog-type.md)
* Branch: `i88-utility-dialog-type` (from main `1f4b1b7`)

---

## 1. Measuring the cause

* HLE trace: after the dialog, each save cycles normally (INIT 1 → VISIBLE 2 → `Update` → QUIT 3 → `ShutdownStart` → FINISHED 4 → NONE 0). A `SavedataInitStart` call made mid-save gets `0x80110001` (busy).
* Save-request path:
  * The function that copies the save data (and prints `Size:%d`) is called through a vtable.
  * The callers were traced back with temporary prints added to the consumer's generated code. Only build output changed, and the originals were restored.
  * The chain runs save-request function → scene-update function.
* The scene-update function calls `sceUtilityMsgDialogGetStatus` every frame and branches on `< 5` (unsigned):
  * 1, 2, 3 and 4 proceed with the dialog;
  * **0** reads `base.result` (+28), `mode` (+52) and `buttonPressed` (+576) from the title's own copy of the MsgDialog params, and on "text + yes" requests a save;
  * the same branch also handles `0x80110381`/`0x80110383` (error mode).
* Conclusion: repsp returned 0 from `MsgDialogGetStatus` even after the savedata utility had finished, so the same yes was handled every frame.

## 2. Implementation

* `UtilityState::last_type` records the type that succeeded in `InitStart` and keeps it after the dialog finishes; `Shutdown` clears it.
* `GetStatusForTypeLocked(type)`:
  * its own type active: the existing transitions;
  * otherwise, when another type is active or ran last: `kSceUtilityErrorInvalidStatus` (`0x80110001`, **inferred**);
  * otherwise: 0.
* Added "shared current type" to `docs/kb/utility.md` §1.
* Corrected the `.PMF` count in #86's work log: 1,803 → 337 files, 5.8 GB → 1,412,313,088 bytes.

## 3. Consumer measurement (headless)

* 1,800 vblanks:
  * AUTOSAVE runs **once** (819,208 bytes written), then SIZES once;
  * the videos `ENSIDE` → `STUDIO9` → `FREEVOLT` play;
  * 1,516 frames, against 189 AUTOSAVEs and 1,074 frames before the change.
* 3,600 vblanks: continues into `BGA/001.PMF`. 1,756 frames; the count barely grows in the later part.

### Next stopping point (outside this issue)

* `user_main` waits on the event flag `AT3plusBGMFlag`, and `at3 thread 0`, which would set it, has already ended.
* Cause: the game reads the whole of `USRDIR/AUDIO/001.AT3` (578,184 bytes) and passes it to `sceAtracSetDataAndGetID`, and repsp returns `0x80630006` (`UNKNOWN_FORMAT`).
  * The file's `fmt ` chunk is `WAVE_FORMAT_EXTENSIBLE` (`0xFFFE`). Its subformat GUID bytes are `BF AA 23 E9 58 CB 71 44 A1 19 FF FA 01 E4 CE 62`, the serialized form of ATRAC3plus `{E923AABF-CB58-4471-A119-FFFA01E4CE62}`.
  * repsp's `kAtrac3PlusSubFormatGuid` is `E9 23 AA BF CB 58 44 41 ...`, which differs in byte order and in the third field.
* This moves to a separate issue (**proposed**).

### Observation

* Between videos, the game calls `scePsmfPlayerGetCurrentStatus` on a player it has already deleted: 298 times in 1,800 vblanks.
* The HLE returns the generic error and logs a warning each time; the game treats this as "not playing".
* Reducing that log volume is follow-up work.

## 4. Verification

* `utility_probe`:
  * in a fresh state both `GetStatus` calls return 0;
  * after a savedata cycle, `MsgDialogGetStatus` returns `0x80110001` and `SavedataGetStatus` returns 0;
  * after a MsgDialog cycle, the reverse;
  * all existing checks pass.
* Builds and CTest are in §5.

## 5. Builds

* **Win64 Debug / Release**: zero warnings in repsp code; CTest **26/26** each.
* **Consumer (local repsp, Release)**: CTest **40/40** with generated code.
* Linux x64 in CI.
