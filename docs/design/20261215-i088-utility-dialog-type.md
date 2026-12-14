# 설계: `sceUtility` GetStatus가 마지막으로 시작한 대화상자 종류를 따른다 (issue #88)

소비자 요구: [reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3). 세이브 생성 확인 MsgDialog("Game Data will be saved in the Memory Stick™...", 자동 응답 yes) 뒤 타이틀이 `sceUtilitySavedataInitStart(AUTOSAVE)`를 끝없이 다시 시작한다(1800 vblank에 189회, 매번 성공).

## 1. 측정 (소비자 호출 지점, **확인됨**)

* 타이틀의 장면 갱신 함수는 매 프레임 `sceUtilityMsgDialogGetStatus`를 부른다. 1·2·3·4이면 대화상자 진행을 따르고, **0**이면 자기 `pspUtilityMsgDialogParams` 사본에서 `base.result`, `mode`, `buttonPressed`를 읽어 "텍스트 대화상자 + yes"이면 저장을 요청한다. **0~4 밖의 값**(부호 없는 비교 `< 5` 실패)이면 이 처리를 건너뛴다.
* repsp는 FINISHED(4)를 읽은 뒤 활성 종류를 "없음"으로 되돌린다. 그래서 세이브 유틸리티가 돌고 끝난 뒤에도 `MsgDialogGetStatus`가 0을 돌려주고, 타이틀은 같은 yes를 매 프레임 다시 처리한다.
* 실기에서 이 반복이 없으려면, 다른 유틸리티(세이브)가 시작된 뒤 `MsgDialogGetStatus`가 0~4 밖의 값을 돌려줘야 한다. 즉 유틸리티 대화상자들은 "현재 종류" 하나를 공유하고, 다른 종류의 `GetStatus`는 오류다(**추정**).

## 2. 변경

* `UtilityState`에 `last_type`(마지막으로 `InitStart`에 성공한 종류)을 둔다. 대화상자가 끝나도 지우지 않는다.
* `SavedataGetStatus`/`MsgDialogGetStatus`:
  * 활성 종류가 자기 종류면 지금처럼 상태를 돌려주고 전이한다.
  * 활성 종류가 없고 `last_type`이 없거나 자기 종류면 0(NONE).
  * 그 밖(다른 종류가 활성이거나 마지막이었음)이면 `kSceUtilityErrorInvalidStatus`(`0x80110001`). 정확한 펌웨어 값은 공개 출처가 없다. repsp는 이미 다른 종류의 `Update`/`ShutdownStart`에 같은 값을 쓰고, 타이틀은 0~4 밖이면 충분하다(**추정**).
* `InitStart`의 "이미 활성" 판정, 상태 전이, 결과 기록은 바꾸지 않는다.
* 다른 소비자 영향: 한 종류의 대화상자가 끝난 뒤 다른 종류의 `GetStatus`를 0으로 기다리는 타이틀이 있으면 달라진다. 릴리스 노트에 적는다.

## 3. 함께 정정

* #86 작업 로그의 "`.PMF` 1,803개(5.8 GB)"는 디렉터리를 두 번 순회한 중복 집계였다. 소비자 디스크의 `.PMF`는 337개, 1,412,313,088바이트다.

## 4. 검증

1. `utility_probe`: 새 상태에서는 두 `GetStatus` 모두 0, 세이브 한 바퀴 뒤 `MsgDialogGetStatus` = `0x80110001`·`SavedataGetStatus` = 0, MsgDialog 한 바퀴 뒤 그 반대. 기존 검사 전부 통과.
2. Win64 Debug/Release에서 repsp 코드 경고 0, Linux는 CI.
3. 소비자: 헤드리스 1800 vblank에서 AUTOSAVE가 반복되지 않고 다음 정지 지점을 보고한다.

---

# Design: `sceUtility` GetStatus follows the most recently started dialog type (issue #88)

Consumer need: [reexec/reZEROP#3](https://github.com/reexec/reZEROP/issues/3). After the save-creation MsgDialog ("Game Data will be saved in the Memory Stick™...", answered yes automatically), the title keeps restarting `sceUtilitySavedataInitStart(AUTOSAVE)`: 189 times in 1,800 vblanks, each succeeding.

## 1. Measurement (consumer call sites, **confirmed**)

* The title's scene-update function calls `sceUtilityMsgDialogGetStatus` every frame.
  * For 1, 2, 3 and 4 it follows the dialog.
  * For **0** it reads `base.result`, `mode` and `buttonPressed` from its own copy of `pspUtilityMsgDialogParams`. On "text dialog + yes" it requests a save.
  * For **values outside 0..4** (the unsigned `< 5` test fails) it skips that handling.
* repsp resets the active type to "none" after FINISHED (4) is read. So `MsgDialogGetStatus` returns 0 even after the savedata utility has run and finished, and the title handles the same yes every frame.
* For this loop not to happen on hardware, `MsgDialogGetStatus` must return a value outside 0..4 once another utility (savedata) has started. In other words the utility dialogs share one current type, and `GetStatus` for another type is an error (**inferred**).

## 2. Changes

* `UtilityState` gains `last_type`: the type that last succeeded in `InitStart`. It is kept after the dialog finishes.
* `SavedataGetStatus`/`MsgDialogGetStatus`:
  * if its own type is active: return the status and transition, as now;
  * if nothing is active and `last_type` is none or its own type: 0 (NONE);
  * otherwise (another type is active, or ran last): `kSceUtilityErrorInvalidStatus` (`0x80110001`).
    * The exact firmware value has no public source. repsp already uses this value for wrong-type `Update`/`ShutdownStart`, and the title only needs something outside 0..4 (**inferred**).
* `InitStart`'s "already active" check, the transitions and result recording are unchanged.
* Effect on other consumers: a title that waits for another type's `GetStatus` to reach 0 after a dialog finishes would behave differently. The release notes say so.

## 3. Correction made alongside

* #86's work log said "1,803 `.PMF` files (5.8 GB)". That count was inflated by walking the directories twice. The consumer's disc holds 337 `.PMF` files, 1,412,313,088 bytes.

## 4. Verification

1. `utility_probe`:
   * in a fresh state both `GetStatus` calls return 0;
   * after a savedata cycle, `MsgDialogGetStatus` returns `0x80110001` and `SavedataGetStatus` returns 0;
   * after a MsgDialog cycle, the reverse;
   * all existing checks pass.
2. Win64 Debug/Release with zero warnings in repsp code; Linux in CI.
3. Consumer: in a headless 1,800-vblank run AUTOSAVE no longer repeats, and the next stopping point is reported.
