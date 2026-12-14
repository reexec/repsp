# 작업 지시: `sceUtility` 대화상자 종류 공유 (issue #88)

설계: [20261215-i088](../design/20261215-i088-utility-dialog-type.md)
브랜치: `i88-utility-dialog-type`(main `1f4b1b7`에서).

1. `src/hle/utility/hle_utility.cpp`: `last_type`과 `GetStatus` 판정(설계 §2).
2. `tools/utility_probe`: 설계 §4의 1.
3. 문서: `docs/kb/utility.md` §1, #86 작업 로그 정정(설계 §3), 작업 로그 `docs/work-logs/20261215-i088-utility-dialog-type.md`.
4. 검증: 설계 §4. 소비자 측정은 `REZEROP_REPSP_DIR` 별도 빌드 디렉터리로, 소비자 추적 파일은 바꾸지 않는다.

지킬 것: 타이틀 이름·주소를 코드·probe에 쓰지 않는다. PPSSPP 코드는 보지 않는다. 출처 없는 값은 **추정**으로 표시한다. 커밋 제목 끝에 `(#88)`. push·PR·merge·tag는 사용자 요청 시에만.

---

# Work order: shared `sceUtility` dialog type (issue #88)

Design: [20261215-i088](../design/20261215-i088-utility-dialog-type.md)
Branch: `i88-utility-dialog-type` (from main `1f4b1b7`).

1. `src/hle/utility/hle_utility.cpp`: `last_type` and the `GetStatus` rule (design §2).
2. `tools/utility_probe`: design §4 item 1.
3. Documents:
   * `docs/kb/utility.md` §1;
   * the correction to #86's work log (design §3);
   * the work log `docs/work-logs/20261215-i088-utility-dialog-type.md`.
4. Verify per design §4. Consumer measurements use the separate `REZEROP_REPSP_DIR` build directory; the consumer's tracked files are not changed.

Must hold:
* no title names or addresses in code or probes;
* PPSSPP code is not read;
* unsourced values are marked **inferred**;
* commit titles end in `(#88)`;
* push, pull request, merge and tag only on the user's request.
