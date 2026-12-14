# 작업 지시: GL 텍스처 범위와 GL 락 (issue #91)

설계: [20261215-i091](../design/20261215-i091-gl-texture-range.md)
브랜치: `i91-gl-texture-range`(main `dec18cb`에서). 커밋 제목 끝에 `(#91)`.

1. `src/gpu/texture_decode.*`, `src/gpu/gl_backend.cpp`: 설계 §2의 1, 테스트 훅.
2. `include/repsp/runtime/stop_recoverable_mutex.h`, `src/runtime/stop_recoverable_mutex.cpp`, scheduler 경계, GL 락 교체: 설계 §2의 2.
3. probe: `ge_probe`, `kernel_sched_probe`(설계 §3).
4. 문서: `ARCHITECTURE.md`(GL 락, 정지 경계), `docs/kb/ge.md`(텍스처 범위), `docs/kb/crash-handling.md`(정지 경계 락), 작업 로그 `docs/work-logs/20261215-i091-gl-texture-range.md`.
5. 검증: 설계 §3. 소비자는 `REZEROP_REPSP_DIR` 별도 빌드로, 창 모드 OpenGL 실행 포함.

지킬 것: 타이틀 이름·주소를 코드·probe에 쓰지 않는다. push·PR·merge·tag는 사용자 요청 시에만.

---

# Work order: GL texture ranges and the GL lock (issue #91)

Design: [20261215-i091](../design/20261215-i091-gl-texture-range.md)
Branch: `i91-gl-texture-range` (from main `dec18cb`). Commit titles end in `(#91)`.

1. `src/gpu/texture_decode.*`, `src/gpu/gl_backend.cpp`: design §2 item 1, plus the test hook.
2. Design §2 item 2:
   * `include/repsp/runtime/stop_recoverable_mutex.h` and `src/runtime/stop_recoverable_mutex.cpp`;
   * the scheduler boundaries;
   * replacing the GL lock.
3. Probes: `ge_probe` and `kernel_sched_probe` (design §3).
4. Documents:
   * `ARCHITECTURE.md` (GL lock, stop boundary);
   * `docs/kb/ge.md` (texture ranges);
   * `docs/kb/crash-handling.md` (locks at the stop boundary);
   * the work log `docs/work-logs/20261215-i091-gl-texture-range.md`.
5. Verify per design §3. The consumer is built separately with `REZEROP_REPSP_DIR`, including a windowed OpenGL run.

Must hold: no title names or addresses in code or probes; push, pull request, merge and tag only on the user's request.
