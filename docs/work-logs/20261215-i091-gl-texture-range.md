# 작업 로그: GL 텍스처 범위와 정지 경계의 GL 락 (issue #91)

* 이슈: [#91](https://github.com/reexec/repsp/issues/91) (소비자 요구: [reexec/reZEROP#5](https://github.com/reexec/reZEROP/issues/5))
* 설계: [20261215-i091-gl-texture-range.md](../design/20261215-i091-gl-texture-range.md)
* 작업 지시: [20261215-i091-gl-texture-range.md](../work-orders/20261215-i091-gl-texture-range.md)
* 브랜치: `i91-gl-texture-range`(main `dec18cb`에서)

---

## 1. 구현

* `src/gpu/texture_decode.*`: `ValidGuestPrefix`(이분 탐색), `DecodableRows`(행 묶음 단위), `DecodeTextureRgba8`가 유효 행만 디코딩하고 나머지는 0으로 두며 센다. 테스트 훅 `DecodeTextureForTest`(`render_backend.h`).
* `src/gpu/gl_backend.cpp`: `HashGuestRange`가 유효 구간을 해시한다. `g_gl.mutex`를 `runtime::StopRecoverableMutex{"gl"}`로 바꿨다.
* `include/repsp/runtime/stop_recoverable_mutex.h`, `src/runtime/stop_recoverable_mutex.cpp`: 이름 있는 락, 소유 호스트 스레드, 등록 목록(함수 지역 정적), `ReleaseStopRecoverableMutexesHeldByCurrentThread()`.
* `src/runtime/scheduler.cpp`: 게스트 스레드 진입점과 인터럽트 전달에서 `GuardedRun`이 실패하면 `ReleaseLocksLeftByStop` → 풀린 락을 경고로 남긴다.
* 문서: `docs/kb/ge.md` §2, `docs/kb/crash-handling.md` §2, `ARCHITECTURE.md` GL 단락.

## 2. 검증

* `ge_probe`: VRAM `0x154000`의 512×512 8888 텍스처(VRAM 뒤 `0x54000`바이트) → 유효 342행은 원래 값, 나머지 170×512 텍셀은 0이고 그 수를 센다. 스위즐은 8행 묶음(336행). VRAM 안의 텍스처는 그대로.
* `kernel_sched_probe` 6b: 게스트 스레드가 `StopRecoverableMutex`를 쥔 채 `RaiseStop` → 정지가 보고되고, 다른 호스트 스레드가 그 락을 잡을 수 있으며, `Released lock 'probe' left held by a stop in stop_with_lock` 경고가 남는다.
* `gl_probe`(GL 문맥 있음) 통과.
* 빌드·CTest는 §4.

## 3. 소비자 측정 (창 모드 OpenGL, `--max-vblanks 3000`)

* **수정 전**(repsp v0.0.41 고정 빌드): 5회 모두 첫 동영상 직후 멈춤(시간 제한 종료, 정지 보고서 없음).
* **수정 후**(로컬 repsp): 23회 중 20회 정상. vblank 한도로 끝나고 표시 약 2,975~2,980(평균 간격 16.9 ms), `CMovie::Uninitialize` 9회, 정지 보고서 정상. 소프트웨어 렌더러와 같은 단계(타이틀 화면, `BGA/001.PMF` + BGM)까지 간다. `Released lock` 경고는 한 번도 나오지 않았다(정상 경로에서는 GL 구간 안에서 정지가 일어나지 않는다).
* **미확정**: 수정 직후 처음 세 번은 첫 동영상에서 멈췄다. 그때 호스트 메인 스레드는 실행이 끝난 뒤 보고서를 만들다 GL 락에서 기다렸고, 게스트 스레드를 돌리는 호스트 스레드는 없었으며, 임시 진단으로 본 치명 정지도 없었다. 그 뒤 같은 바이너리와 다시 빌드한 바이너리로 20회(PowerShell 시작 7회, bash 시작 13회, 수정 전 실행 직후 3회 포함) 재현되지 않았다. 원인(드라이버 상태, 실행 환경, 다른 경합)은 확정하지 못했다. 다시 나오면 소비자 앱에서 `GuardedRun` 결과를 바로 출력하고 `dbghelp` 스택 덤프로 GL 락 소유자를 찾는다(**후속 과제**).
* 측정 중 진단을 위해 repsp `scheduler.cpp`와 소비자 `main.cpp`에 넣은 임시 출력은 모두 되돌렸다.

## 4. 빌드

* **Win64 Debug / Release**: repsp 코드 경고 0, CTest **26/26**(각각, `gl_probe` 포함).
* **소비자(로컬 repsp, Release)**: 생성 코드 포함 CTest **40/40**.
* Linux x64는 CI.

---

# Work Log: GL texture ranges and the GL lock across stops (issue #91)

* Issue: [#91](https://github.com/reexec/repsp/issues/91) (consumer request: [reexec/reZEROP#5](https://github.com/reexec/reZEROP/issues/5))
* Design: [20261215-i091-gl-texture-range.md](../design/20261215-i091-gl-texture-range.md)
* Work order: [20261215-i091-gl-texture-range.md](../work-orders/20261215-i091-gl-texture-range.md)
* Branch: `i91-gl-texture-range` (from main `dec18cb`)

---

## 1. Implementation

* `src/gpu/texture_decode.*`:
  * `ValidGuestPrefix` (binary search) and `DecodableRows` (by row group);
  * `DecodeTextureRgba8` decodes only valid rows, and leaves the rest 0 and counts them;
  * test hook `DecodeTextureForTest` (`render_backend.h`).
* `src/gpu/gl_backend.cpp`: `HashGuestRange` hashes the valid prefix, and `g_gl.mutex` is now `runtime::StopRecoverableMutex{"gl"}`.
* `include/repsp/runtime/stop_recoverable_mutex.h`, `src/runtime/stop_recoverable_mutex.cpp`: a named lock that records its owner host thread, a registry (function-local static), and `ReleaseStopRecoverableMutexesHeldByCurrentThread()`.
* `src/runtime/scheduler.cpp`: when `GuardedRun` fails in the guest-thread entry or interrupt delivery, `ReleaseLocksLeftByStop` releases the locks and logs each one as a warning.
* Documents: `docs/kb/ge.md` §2, `docs/kb/crash-handling.md` §2, and the GL paragraph of `ARCHITECTURE.md`.

## 2. Verification

* `ge_probe`, for a 512×512 8888 texture at VRAM `0x154000` (running `0x54000` bytes past VRAM):
  * the 342 valid rows keep their values;
  * the remaining 170×512 texels are 0 and are counted;
  * swizzled, whole 8-row groups only (336 rows);
  * a texture inside VRAM is unchanged.
* `kernel_sched_probe` 6b: a guest thread calls `RaiseStop` while holding a `StopRecoverableMutex`. The stop is reported, another host thread can take the lock, and the warning `Released lock 'probe' left held by a stop in stop_with_lock` is logged.
* `gl_probe` (GL context present) passes.
* Builds and CTest are in §4.

## 3. Consumer measurement (windowed OpenGL, `--max-vblanks 3000`)

* **Before the fix** (build pinned to repsp v0.0.41): all 5 runs hung right after the first video; they ended by timeout with no stop report.
* **After the fix** (local repsp): 20 of 23 runs were normal.
  * They end at the vblank limit with about 2,975–2,980 frames (mean interval 16.9 ms), `CMovie::Uninitialize` 9 times, and a normal stop report.
  * They reach the same stage as the software renderer: the title screen, `BGA/001.PMF` plus BGM.
  * No `Released lock` warning appeared; on the normal path no stop happens inside a GL section.
* **Unresolved**: the first three runs right after the fix hung at the first video.
  * The host main thread, having finished the run, was waiting on the GL lock while building the report.
  * No host thread was running a guest thread, and a temporary diagnostic showed no fatal stop.
  * The hang did not recur in the next 20 runs, with the same binary and with a rebuilt one: 7 started from PowerShell and 13 from bash, including 3 right after runs of the old build.
  * The cause (driver state, run environment, another race) is not established.
  * If it recurs: print the `GuardedRun` result immediately in the consumer app, and find the GL lock owner with a `dbghelp` stack dump (**follow-up**).
* The temporary diagnostic prints added to repsp `scheduler.cpp` and the consumer's `main.cpp` during measurement were all reverted.

## 4. Builds

* **Win64 Debug / Release**: zero warnings in repsp code; CTest **26/26** each, including `gl_probe`.
* **Consumer (local repsp, Release)**: CTest **40/40** with generated code.
* Linux x64 in CI.
