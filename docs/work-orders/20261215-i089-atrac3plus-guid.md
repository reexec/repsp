# 작업 지시: ATRAC3plus GUID (issue #89)

설계: [20261215-i089](../design/20261215-i089-atrac3plus-guid.md)
브랜치: `i88-utility-dialog-type`에서 이어 간다(AGENTS.md: main이 아니면 새 브랜치를 만들지 않는다). 커밋 제목 끝에 `(#89)`.

1. `src/hle/atrac/hle_atrac.cpp` 상수와 주석.
2. `tools/atrac_probe`: 독립 GUID 상수, 옛 바이트 순서 거부 검사.
3. `docs/kb/atrac3plus.md` 정정, 작업 로그 `docs/work-logs/20261215-i089-atrac3plus-guid.md`.
4. 검증: 설계 §3. 소비자는 `REZEROP_REPSP_DIR` 별도 빌드로.

지킬 것: 타이틀 이름·주소를 코드·probe에 쓰지 않는다. push·PR·merge·tag는 사용자 요청 시에만.

---

# Work order: ATRAC3plus GUID (issue #89)

Design: [20261215-i089](../design/20261215-i089-atrac3plus-guid.md)
Branch: continues on `i88-utility-dialog-type`. AGENTS.md: no new branch is made when not on main. Commit titles end in `(#89)`.

1. The constant and its comment in `src/hle/atrac/hle_atrac.cpp`.
2. `tools/atrac_probe`: an independent GUID constant, and a check that the old byte order is rejected.
3. Correct `docs/kb/atrac3plus.md`; write the work log `docs/work-logs/20261215-i089-atrac3plus-guid.md`.
4. Verify per design §3; the consumer is built separately with `REZEROP_REPSP_DIR`.

Must hold: no title names or addresses in code or probes; push, pull request, merge and tag only on the user's request.
