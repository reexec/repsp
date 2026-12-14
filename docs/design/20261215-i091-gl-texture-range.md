# 설계: GL 텍스처 범위와 정지 경계의 GL 락 (issue #91)

소비자 요구: [reexec/reZEROP#5](https://github.com/reexec/reZEROP/issues/5). 창 모드 OpenGL 렌더러에서 그 타이틀은 첫 동영상 직후 멈춘다. 헤드리스와 `--renderer sw`는 타이틀 화면까지 간다(소비자 `docs/analysis/boot.md` §3).

## 1. 측정 (**확인됨** / 원인 일부 **추정**)

1. **폴트**: `user_main` 게스트 스레드가 게스트 `0x04200002`(2 MiB VRAM 바로 뒤)에서 접근 위반으로 정지한다(호스트 주소에서 512 MiB 창 기준으로 환산, **추정**). 동영상 프레임은 `0x04154000`에 있다. GL 백엔드 텍스처 캐시는 선언된 텍스처 전체를 `DecodeTextureLevelRgba8`로 디코딩하고, 디코더는 범위 검사 없는 `GuestMemory::ReadU*`로 읽는다. 512×512×4바이트면 `0x04254000`까지 읽어 VRAM 끝을 넘는다(**추정**: 크기는 GE 상태에서 온다). 소프트웨어 렌더러는 그리는 텍셀만 읽어서 일어나지 않는다.
2. **같은 범위의 해시**: `HashGuestRange`는 범위 일부가 유효하지 않으면 0을 돌려준다. 그런 텍스처는 내용이 바뀌어도 캐시가 알아채지 못한다(동영상 텍스처).
3. **호스트 멈춤**: 정지(`RaiseStop`)와 게스트 폴트는 Windows에서 SEH, Linux에서 `siglongjmp`로 풀린다. 그 사이의 C++ 소멸자가 돌지 않아 `LockGl()`의 `std::unique_lock`이 GL 락을 놓지 않는다. 호스트 메인 스레드는 정지 보고서를 만들다 `GetOpenGlStats` → `LockGl`에서 영원히 기다리고, 보고서가 나오지 않으며 창 닫기에도 응답하지 않는다(걸린 프로세스의 스택 덤프로 확인). scheduler 자신의 락에는 이미 경계 복구가 있다(`TrackedMutex`, `AbortIfMutexHeldAfterGuardedRun`). GL 락에는 없다.

## 2. 변경

1. **유효 구간만 읽기**(`src/gpu`):
   * `ValidGuestPrefix(addr, size)`: `addr`부터 연속으로 유효한 바이트 수(`GuestMemory::IsValidAddress`로 이분 탐색).
   * `DecodeTextureRgba8`: 텍스처 데이터 범위 전체가 유효하면 지금과 같다. 아니면 행 묶음(선형 1행, swizzle 8행, DXT 4행) 단위로 유효 구간에 완전히 든 행만 디코딩하고, 나머지 텍셀은 투명한 검은색(`0x00000000`)으로 두고 `bad_texels`에 센다. CLUT는 기존 경로 그대로 둔다.
   * `HashGuestRange`: 유효 구간만 해시한다(0이 아니라). 그래서 범위가 VRAM 끝을 넘는 텍스처도 내용 변화가 캐시에 보인다.
   * PSP VRAM의 2 MiB 뒤 미러 동작은 흉내 내지 않는다(공개 출처 없음, **미확정**).
2. **정지 경계에서 풀리는 락**(`src/runtime`):
   * `runtime::StopRecoverableMutex`(이름 있음): `lock`/`unlock`/`try_lock`, 소유 호스트 스레드 기록, 전역 목록에 등록.
   * `ReleaseStopRecoverableMutexesHeldByCurrentThread()`: 현재 호스트 스레드가 쥔 것을 모두 풀고 이름을 돌려준다.
   * scheduler는 게스트 스레드 진입점과 인터럽트 전달에서 `GuardedRun`이 실패하면 곧바로 이것을 부르고 풀린 락을 로그에 남긴다. 그 뒤 정지 처리는 지금과 같다(보고서가 나온다).
   * GL 백엔드 `g_gl.mutex`를 `StopRecoverableMutex("gl")`로 바꾼다.

## 3. 검증

1. 새 테스트 훅 `DecodeTextureForTest`(`render_backend.h`): VRAM 끝에 걸친 512×512 8888 텍스처를 디코딩해도 폴트가 없고, 유효 행은 원래 값, 범위 밖 텍셀은 0이며 그 수를 센다. `ge_probe`에 넣는다.
2. `kernel_sched_probe`: 게스트 스레드가 `StopRecoverableMutex`를 쥔 채 `RaiseStop`하면, 정지가 보고되고 그 락을 다른 스레드가 다시 잡을 수 있다.
3. 기존 probe 전부 통과, Win64 Debug/Release에서 repsp 코드 경고 0, Linux는 CI.
4. 소비자: 창 모드 OpenGL에서 첫 동영상을 지나 소프트웨어 렌더러와 같은 단계까지 간다.

---

# Design: GL texture ranges and the GL lock across stops (issue #91)

Consumer need: [reexec/reZEROP#5](https://github.com/reexec/reZEROP/issues/5). With the windowed OpenGL renderer that title hangs right after its first video; headless and `--renderer sw` runs reach the title screen (consumer `docs/analysis/boot.md` §3).

## 1. Measurement (**confirmed**; parts of the cause **inferred**)

1. **Fault**: the `user_main` guest thread stops on an access violation at guest `0x04200002`, just past the 2 MiB VRAM. That guest address is converted from the host address against the 512 MiB window (**inferred**).
   * The video frame lives at `0x04154000`.
   * The GL backend's texture cache decodes the whole declared texture with `DecodeTextureLevelRgba8`, and the decoder reads with unchecked `GuestMemory::ReadU*`.
   * A 512×512×4-byte texture reaches `0x04254000`, past the end of VRAM (**inferred**: the size comes from GE state).
   * The software renderer only reads the texels it draws, so it does not fault.
2. **Hash of the same range**: `HashGuestRange` returns 0 when part of the range is invalid, so the cache cannot notice when such a texture changes (the video texture).
3. **Host hang**:
   * Stops (`RaiseStop`) and guest faults unwind through SEH on Windows and `siglongjmp` on Linux. The C++ destructors in between never run, so the `std::unique_lock` from `LockGl()` keeps the GL lock.
   * The host main thread, building the stop report, then waits forever in `GetOpenGlStats` → `LockGl`. No report appears, and the window ignores close. This was confirmed with a stack dump of the hung process.
   * The scheduler's own lock already has boundary recovery (`TrackedMutex`, `AbortIfMutexHeldAfterGuardedRun`); the GL lock has none.

## 2. Changes

1. **Read only the valid range** (`src/gpu`):
   * `ValidGuestPrefix(addr, size)`: the number of contiguous valid bytes from `addr`, found by binary search with `GuestMemory::IsValidAddress`.
   * `DecodeTextureRgba8`: unchanged when the whole texture data range is valid. Otherwise:
     * only rows whose row group (1 row linear, 8 swizzled, 4 DXT) lies wholly inside the valid prefix are decoded;
     * the other texels are transparent black (`0x00000000`) and are counted in `bad_texels`;
     * the CLUT path is unchanged.
   * `HashGuestRange` hashes the valid prefix instead of returning 0, so changes to a texture whose range crosses the end of VRAM are visible to the cache.
   * PSP VRAM mirrors past 2 MiB are not emulated (no public source, **unresolved**).
2. **Locks released at the stop boundary** (`src/runtime`):
   * `runtime::StopRecoverableMutex` (named): `lock`/`unlock`/`try_lock`, records its owner host thread, and registers itself in a global list.
   * `ReleaseStopRecoverableMutexesHeldByCurrentThread()` releases every one the current host thread holds and returns their names.
   * When `GuardedRun` fails in the guest-thread entry or in interrupt delivery, the scheduler calls it at once and logs the locks released. Stop handling is otherwise unchanged, so the report appears.
   * The GL backend's `g_gl.mutex` becomes `StopRecoverableMutex("gl")`.

## 3. Verification

1. A new test hook `DecodeTextureForTest` (`render_backend.h`), checked in `ge_probe`: a 512×512 8888 texture crossing the end of VRAM decodes without a fault; valid rows keep their values; texels out of range are 0 and are counted.
2. `kernel_sched_probe`: when a guest thread calls `RaiseStop` while holding a `StopRecoverableMutex`, the stop is reported and another thread can take the lock again.
3. All existing probes pass; Win64 Debug/Release with zero warnings in repsp code; Linux in CI.
4. Consumer: windowed OpenGL gets past the first video to the same stage as the software renderer.
