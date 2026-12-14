# 아키텍처 및 소비자 계약

repsp는 여러 PSP 타이틀 정적 재컴파일 프로젝트가 공유하는 공용 런타임 라이브러리입니다. 특정 타이틀의 식별자나 주소를 포함하지 않습니다.

---

## 1. 계층 구조 (Layer Architecture)

레이어는 아래에서 위로 단방향으로만 의존합니다:

```mermaid
flowchart BT
    PLAT["repsp_platform<br/>Virtual memory, Guarded run (SEH/signals), Host threads, SDL3 display/input/audio"]
    MOD["repsp_module<br/>PARAM.SFO parser, PRX loader"]
    RT["repsp_runtime<br/>GuestMemory, NID registry & names, Scheduler + IRQ stack, VFS, VblankClock"]
    GPU["repsp_gpu<br/>GE display list interpreter & software rasterizer"]
    REC["repsp_recomp<br/>Lifter-neutral CPU contract, MIPS ABI helpers, C memory API"]
    CODEC["repsp_codec<br/>AtracDecoder / SilentDecoder, AvcDecoder / BlankAvcDecoder"]
    HLEK["repsp_hle_kernel<br/>Kernel/UMD HLE"]
    HLEG["repsp_hle_ge<br/>sceGe_user HLE"]
    HLED["repsp_hle_display<br/>sceDisplay HLE"]
    HLEC["repsp_hle_ctrl<br/>sceCtrl HLE & ring buffer"]
    HLEDM["repsp_hle_dmac<br/>sceDmacMemcpy HLE"]
    HAUD["repsp_hle_audio<br/>sceAudio HLE & mixer"]
    HSAS["repsp_hle_sascore<br/>sceSasCore VAG synth"]
    HATR["repsp_hle_atrac<br/>sceAtrac3plus & AU queue"]
    HMPEG["repsp_hle_mpeg<br/>sceMpeg HLE, PSMF & PS demux"]
    HUTIL["repsp_hle_utility<br/>sceUtility Savedata & MsgDialog"]

    MOD --> PLAT
    RT --> MOD
    RT --> PLAT
    CODEC --> RT
    GPU --> RT
    REC --> RT
    HLEK --> REC
    HLEG --> REC
    HLEG --> GPU
    HLED --> REC
    HLED --> PLAT
    HLEC --> REC
    HLEC --> PLAT
    HLEDM --> REC
    HAUD --> REC
    HAUD --> PLAT
    HSAS --> REC
    HATR --> REC
    HATR --> CODEC
    HMPEG --> REC
    HMPEG --> CODEC
    HUTIL --> REC
    HUTIL --> PLAT
```

| 타깃 | 별칭 | 공개 헤더 경로 | 주요 책임 |
|---|---|---|---|
| `repsp_platform` | `repsp::platform` | `include/repsp/platform/` | 가상 메모리 예약/commit/보호, 보호 실행(`GuardedRun`), 호스트 스레드 생성/CPU 시간, 파일 경로, SDL3 창/RGBA8 출력, UI 스레드 키보드·게임패드 스냅샷(`InputBackend`) |
| `repsp_module` | `repsp::module` | `include/repsp/module/` | `PARAM.SFO` 바이너리 파서, PRX 로더 및 재배치 (`ParsePrx`, `RelocateToBuffer`), ISO9660 이미지 리더 (`IsoImage`) |
| `repsp_runtime` | `repsp::runtime` | `include/repsp/runtime/` | 게스트 물리 메모리, 미러 접기, NID 레지스트리·SHA-1 이름표(`nid_names.h`), 커널 객체 표, `Clock`, `Vfs`, `UserPartition`, 단일 코어 `Scheduler`·인터럽트 큐·게스트 함수 호출, 공유 `VblankClock` |
| `repsp_codec` | `repsp::codec` | `include/repsp/codec/` | 코덱 디코더 계약 (`AtracDecoder`/`SilentDecoder`, `AvcDecoder`/`BlankAvcDecoder`) |
| `repsp_gpu` | `repsp::gpu` | `include/repsp/gpu/` | GE 디스플레이 리스트 해석기(`GeInterpreter`), 소프트웨어 래스터라이저(기본) 및 OpenGL 3.3 Core 백엔드(`RenderBackend`, 공용 `texture_decode`) |
| `repsp_recomp` | `repsp::recomp` | `include/repsp/recomp/` | lifter 중립 CPU 콜백 계약(`repsp_guest_cpu_ops`), 인자/반환 도우미(GPR/FPR), C 메모리 접근 함수, 안전점 `repsp_recomp_poll` |
| `repsp_hle_kernel` | `repsp::hle_kernel` | `include/repsp/hle/` | `KernelConfig` 기반 커널/UMD/Impose HLE 108개 함수 등록(`repsp::hle::kernel::Register`), 오류 코드 정의(`kernel_errors.h`) |
| `repsp_hle_ge` | `repsp::hle_ge` | `include/repsp/hle/ge.h` | `sceGe_user` 7개 NID 등록(`repsp::hle::ge::Register`), `SIGNAL`/`FINISH` 인터럽트 콜백 전달 |
| `repsp_hle_display` | `repsp::hle_display` | `include/repsp/hle/display.h` | `sceDisplay` 6개 NID 등록(`repsp::hle::display::Register`), `VblankClock` 구독, RGBA8 변환 및 BMP 프레임 덤프 |
| `repsp_hle_ctrl` | `repsp::hle_ctrl` | `include/repsp/hle/ctrl.h` | `sceCtrl` 3개와 `sceHprm` 6개(리모컨 없음) NID 등록(`repsp::hle::ctrl::Register`), `VblankClock` 기반 64항목 입력 링 버퍼, 테스트/스크립트용 `SetInputSource` 주입 |
| `repsp_hle_dmac` | `repsp::hle_dmac` | `include/repsp/hle/dmac.h` | `sceDmac` `sceDmacMemcpy` NID 등록(`repsp::hle::dmac::Register`) |
| `repsp_hle_audio` | `repsp::hle_audio` | `include/repsp/hle/audio.h` | `sceAudio` 6개 NID 등록, 8채널 이중 버퍼 대기, 끌어가기(pull) 믹서 및 더미 단조 시계 동기 |
| `repsp_hle_sascore` | `repsp::hle_sascore` | `include/repsp/hle/sascore.h` | `sceSasCore` 13개 NID 등록, Sony VAG ADPCM/ADSR 32-보이스 믹서(드라이 전용 리버브) |
| `repsp_hle_atrac` | `repsp::hle_atrac` | `include/repsp/hle/atrac.h` | `sceAtrac3plus` 13개 NID 등록, RIFF 파서·스트림 상태 머신 (`repsp::codec::AtracDecoder` 사용) |
| `repsp_hle_mpeg` | `repsp::hle_mpeg` | `include/repsp/hle/mpeg.h` | `sceMpeg` 24개와 `scePsmfPlayer` 12개 NID 등록, PSMF 파서, MPEG-2 PS/PES 디먹서, 링 버퍼 게스트 콜백, AVC/ATRAC AU 큐 (`repsp::codec` 디코더 사용) |
| `repsp_hle_utility` | `repsp::hle_utility` | `include/repsp/hle/utility.h` | `sceUtility` 15개 NID 등록(Savedata·MsgDialog·SystemParamInt·모듈 로드/언로드), 단일 다이얼로그 상태 머신, 호스트 평문 슬롯/`PARAM.SFO` 입출력, `DialogPolicy` |

---

## 2. 소비자 계약 (Consumer Contract)

### 2.1. CMake 연동

소비자 프로젝트는 repsp를 서브모듈로 추가한 후 최상위 `add_subdirectory`로 포함하고 공개 별칭 타깃(`repsp::*`)만 링크합니다:

```cmake
add_subdirectory(third_party/repsp)

target_link_libraries(my_game PRIVATE
    repsp::platform
    repsp::module
    repsp::runtime
    repsp::recomp
    repsp::hle_kernel
)
```

repsp가 제공하는 컴파일 플래그 도우미 `repsp_apply_host_flags(<target>)`를 사용하여 C11/C++20 표준 및 경고 설정을 동일하게 맞출 수 있습니다.

### 2.2. CPU 레지스터 계약 (`guest_cpu.h`)

repsp는 레지스터 파일을 직접 소유하지 않으며, 특정 lifter의 내부 구조에 의존하지 않습니다. 소비자의 lifter 어댑터는 시작 시 `repsp_guest_cpu_ops` 콜백 표를 등록합니다:

```c
typedef struct repsp_guest_cpu_ops
{
    uint32_t context_size;                        /* bytes of one saved context */
    void (*save)(void* context);                  /* live register file -> context */
    void (*restore)(const void* context);         /* context -> live register file */
    uint32_t (*get_gpr)(int index);               /* MIPS GPR 0..31 */
    void (*set_gpr)(int index, uint32_t value);
    void (*call_guest)(uint32_t address);         /* run a guest function until it returns */
    uint32_t (*get_fpr)(int index);               /* MIPS COP1 FPR 0..31 bit pattern */
    void (*set_fpr)(int index, uint32_t value);
} repsp_guest_cpu_ops;

void repsp_recomp_register_cpu(const repsp_guest_cpu_ops* ops);
```

### 2.3. MIPS 호출 규약 도우미 (`recomp_helpers.h`)

PSP 펌웨어 호출 규약에 따라 인자와 반환값을 읽고 쓰는 C++ 인라인 도우미를 제공합니다:

* `repsp::recomp::Arg<T>(size_t index)`:
  * 0..3: `$a0..$a3` (GPR 4..7)
  * 4..7: `$t0..$t3` (GPR 8..11)
  * 8 이상: 스택 `$sp + (index - 8) * 4`에서 읽기
  * 포인터 타입 `T*`인 경우 게스트 주소를 호스트 포인터로 자동 변환 (0은 `nullptr`)
* `repsp::recomp::Return(uint32_t value)`: `$v0` (GPR 2)에 설정
* `repsp::recomp::Return(uint64_t value)`: `$v0` (GPR 2)와 `$v1` (GPR 3)에 분할 설정

### 2.4. C 메모리 접근 인터페이스

재컴파일된 C 코드나 어댑터의 빠른 경로 생성을 위해 C linkage 메모리 함수를 제공합니다:

```c
uint8_t* repsp_guest_base(void);
uint32_t repsp_guest_mask(void);                 /* 0x1FFFFFFF */
uint8_t* repsp_guest_translate(uint32_t addr);

uint8_t repsp_guest_read8(uint32_t addr);
uint16_t repsp_guest_read16(uint32_t addr);
uint32_t repsp_guest_read32(uint32_t addr);
uint64_t repsp_guest_read64(uint32_t addr);

void repsp_guest_write8(uint32_t addr, uint8_t val);
void repsp_guest_write16(uint32_t addr, uint16_t val);
void repsp_guest_write32(uint32_t addr, uint32_t val);
void repsp_guest_write64(uint32_t addr, uint64_t val);
```

### 2.5. NID 호출 규칙

재컴파일 코드의 임포트 스텁은 `repsp_recomp_hle_call(uint32_t nid)`을 호출합니다.
1. 등록된 NID인 경우 등록된 핸들러가 실행됩니다.
2. 미구현 NID인 경우 최초 호출 시 경고 로그를 기록하고, 호출 횟수를 통계에 누적하며, `$v0` (GPR 2)에 `0x80020002` (`SCE_KERNEL_ERROR_NOTIMPLEMENTED`)를 설정합니다.
3. 환경 변수 `REPSP_STOP_ON_UNIMPLEMENTED=1`이 설정되거나 레지스트리에 설정된 경우 미구현 NID 호출 시 `repsp::platform::RaiseStop`을 통해 가장 가까운 `GuardedRun`을 즉시 정지합니다.

### 2.6. 실행 모듈 로더 계약 (`prx.h`, `prx_loader.h`)

PSP 재배치 가능 모듈(PRX, `e_type 0xFFA0`)과 고정 주소 실행 파일(`ET_EXEC`, `e_type 2`)을 검증하고 배치합니다:
* `repsp::module::ParsePrx`: 메모리 쓰기 없이 ELF 헤더, 세그먼트, 모듈 정보, 임포트/익스포트 표를 파싱하고 `LoadedPrx` 정보를 반환합니다. PRX는 `base`에 맞추어 `SHT_PRXRELOC` 재배치를 적용하고, `ET_EXEC`은 재배치 없이 가장 낮은 `PT_LOAD` `p_vaddr`과 `base`가 일치할 때만 허용합니다.
* `repsp::module::RelocateToBuffer`: 세그먼트를 `base` 기준 레이아웃 버퍼로 펼치고(PRX는 재배치 적용, `ET_EXEC`은 링크 주소 그대로 복사) 바이트 벡터를 반환합니다. 독립 구현(lifter)과의 바이트 단위 교차 검증에 사용됩니다.
* `repsp::runtime::LoadPrx`: `RelocateToBuffer` 결과를 `GuestMemory`의 `base` 위치에 복사하고 BSS를 0으로 초기화하며, 대상 범위가 유효한 커밋 범위 내인지 검증합니다.

### 2.7. 보호 실행 및 정지 계약 (`guarded_run.h`)

하드웨어 결함(fault) 및 제어된 실행 정지(디스패치 미스, 미구현 NID/명령 등)를 감지하고 보고하기 위한 보호 실행 메커니즘을 제공합니다:
* `GuardedRun(fn)`: 함수를 보호 컨텍스트 내에서 실행합니다. 결함 또는 정지가 발생하면 `GuardedRunResult`를 반환합니다 (`succeeded`, `stopped`, `stop_reason`).
* `repsp::platform::RaiseStop(reason)` 및 C API `repsp_raise_stop(reason)`: 현재 실행 중인 가장 안쪽 `GuardedRun`을 정지시키고 `stop_reason`을 전달합니다. Win32에서는 전용 SEH 예외 코드(`0xE0000001`)를 사용하고 Linux에서는 스레드별 `siglongjmp`를 사용합니다.
* **제약사항**: 정지를 유발한 C 프레임과 이를 감싸는 `GuardedRun` 호출 사이에는 **소멸자(destructor)를 가진 C++ 스택 프레임이 존재하지 않아야 합니다**. SEH 및 `siglongjmp` 언와인딩 과정에서 C++ 스택 소멸자가 호출되지 않으므로, 게스트 실행 스택은 순수 C 호출 규약으로 구성되어야 합니다.
* **크래시 핸들러 및 실행 로그 (`crash_handler.h`, `exec_history.h`)**: `InstallCrashHandler(const CrashConfig&)`는 Win32 SEH(`SetUnhandledExceptionFilter`), POSIX 시그널(`SIGSEGV`, `SIGABRT`, `SIGFPE`, `SIGILL`, `SIGBUS`), `std::set_terminate`, `SIGABRT`를 포착해 크래시 보고서(`crash_report_*.txt`)와 미니덤프(`crash_dump_*.dmp`)를 기록하고 기존 종료 경로로 전달합니다. `SetCrashReportExtra`, `SetCrashGuestMemoryRange`, `RegisterCrashCleanupCallback`, `SetLogFile`/`FlushLogFile`/`CloseLogFile`, `RegisterRuntimeCrashProvider`, `NoteGuestEntry`로 런타임 실행 이력(`stop_reason`, `scheduler_mutex_owner_*`, 스레드별 최근 게스트 진입/HLE 호출)과 앱 컨텍스트를 함께 남깁니다. `crash_probe`로 6가지 종료 경로를 검증합니다.

### 2.8. 커널 설정 및 스케줄러 계약 (`kernel.h`, `scheduler.h`)

* 소비자는 `repsp::hle::kernel::Register(const KernelConfig&)`를 통해 장치 마운트(`disc0:`, `umd0:`, `ms0:` 등), 로드된 메인 모듈 이미지 범위(`module_image_base`, `module_image_size`)를 등록하고 커널·UMD·Impose HLE 함수를 활성화합니다.
* **디스크 이미지 마운트 (#82)**: `KernelMount::host_path`가 일반 파일이면 ISO9660 이미지(`repsp::module::IsoImage`, `include/repsp/module/iso9660.h`)로 열어 읽기 전용으로 마운트합니다(열 수 없으면 오류 로그 후 그 장치는 마운트하지 않음). 폴더는 지금처럼 호스트 폴더 마운트입니다. `runtime::Vfs::ResolveNode`가 호스트 경로 또는 이미지 항목을 돌려주고, `sceIoOpen`/`Read`/`Lseek`/`Close`(동기·비동기), `sceIoGetstat`(이미지 항목의 시간 필드는 0), `sceKernelLoadModule`이 둘 다 다룹니다. 기존 `Vfs::Resolve`는 이미지 마운트에서 `kNotHostPath`를 돌려줍니다. `disc0:`/`umd0:`의 `sce_lbn<lbn>_size<size>` 경로(`0x` 16진 또는 10진)는 이미지의 섹터 `lbn`부터 `size` 바이트를 파일처럼 열며, 폴더 마운트에서는 `ENOENT`입니다. 소비자는 실행 파일과 `PARAM.SFO`를 `IsoImage::ReadWholeFile`로 읽을 수 있습니다.
* UMD 교체 호스트 API(`include/repsp/hle/umd.h`): `repsp::hle::umd::IsReplacePermitted()`, `GetDriveStat()`, `EjectDisc()`, `InsertDisc(disc_root)`(폴더 또는 ISO 이미지 파일), `SetReadyDelayMs(ms)`를 제공합니다. `sceUmdReplacePermit()`/`Prohibit()`로 허용 플래그(기본 금지)를 제어하며, 꺼내면 `disc0:`/`umd0:` 마운트를 해제해 `NOT_PRESENT`(0x01)가 되고, 넣으면 새 폴더로 재마운트한 뒤 `PRESENT|CHANGED`를 거쳐 설정 지연(기본 500 ms, 실기 시간 출처 없음) 후 `0x32`(`READY`)로 전이하며 `sceUmdWaitDriveStat*` 대기자를 깨웁니다. 상태가 바뀔 때마다 `sceUmdRegisterUMDCallBack`으로 등록한 콜백(하나)에 새 상태를 인자로 알리고, `sceUmdWaitDriveStatCB`는 대기 중 콜백을 실행합니다. 꺼낸 동안 `disc0:`/`umd0:` 열기·읽기는 `SCE_ERROR_ERRNO_ENODEV`로 실패합니다.
* `IoFileMgrForUser::sceIoDevctl`은 `ms0:` 여유 공간 조회(`0x02425818`)를 지원하며 호스트 디스크 여유 공간을 32비트 부호 있는 곱셈이 넘치지 않도록 최대 1 GiB로 잘라 반환합니다. `sceSuspendForUser::sceKernelVolatileMemTryLock`/`Unlock`은 `0x08400000` 4 MiB 휘발성 메모리 잠금을 제공합니다.
* `repsp::runtime::GetScheduler()`는 `CreateThread`로 첫 `module_start` 스레드를 만들고 `Run(entry_thread_uid)`로 단일 코어 바톤 스케줄러를 구동합니다. 게스트 워커 스레드 내부의 `RaiseStop`이나 하드웨어 결함은 각 워커의 `GuardedRun`이 포착한 뒤, 모든 워커를 join하고 호출자 스레드의 바깥 `GuardedRun`으로 전파합니다. 교착 시에는 모든 스레드와 대기 대상을 담아 `RaiseStop`으로 멈춥니다.
* **인터럽트 전달 및 안전점 계약**: `Scheduler::QueueInterrupt`로 적재된 인터럽트(예: GE `SIGNAL`/`FINISH`)는 `repsp_recomp_hle_call` 종료 시점, `repsp_recomp_poll()`, 유휴 루프 등 안전점에서 16 KiB 커널 인터럽트 스택(`0x08010000`)을 사용해 전달됩니다. 인터럽트 핸들러 안에서는 블로킹 대기·명시적 양보(`WaitCurrent`/`YieldCurrent`)가 금지되며 위반 시 즉시 `RaiseStop`으로 정지합니다. `Scheduler::Poll()`은 인터럽트 전달 → 만료된 시간 제한 대기(`DelayThread`·timeout 대기) 깨우기(`ExpireTimedWaitsLocked`, 시간 제한 대기 스레드가 없으면 시계 미조회) → `YieldIfPreempted()` 순서로 동작합니다.
* **스레드 문맥 게스트 함수 호출**: `Scheduler::CallGuestFunction(entry, a0, a1, a2, a3)`는 현재 실행 중인 게스트 스레드 컨텍스트 위에서 레지스터(특히 호출자 보존 `$s0..$s7`, `$fp`, `$sp`, `$ra`)를 저장·복원한 뒤 게스트 함수(예: `sceMpegRingbufferPut` 읽기 콜백)를 호출하고 `$v0`를 반환합니다. 인터럽트 스택으로 전환하지 않으므로 콜백 내부에서 블로킹 커널 대기(`sceIoRead`, `sceKernelDelayThread` 등)가 정상 동작합니다.
* 환경 변수 `REPSP_HLE_TRACE=1` 및 `REPSP_HLE_TRACE_LIMIT=<N>`으로 HLE 호출 추적을 제어하고 `PrintKernelSummary()`로 호출 횟수, 스레드, 열린 파일, 할당 블록을 요약할 수 있습니다.
* 환경 변수 `REPSP_SCHED_STATS=1` 또는 `Scheduler::SetWakeLatencyProfiling(true)`로 스레드 기상 지연(`GetWakeLatencyStats()`, `FormatWakeLatencyStats()`)을 원인(`Delay`, `Audio` 등)·우선순위 구간별로 계측할 수 있습니다(비활성 시 기록 오버헤드 없음).
* **정지·대기 시 스택·잠금 계약**: `NidRegistry::Invoke`는 핸들러 실행 중 스택에 소유 객체(`std::function`, `std::string`)를 두지 않으며, `RaiseStop`/`WaitCurrent`/`YieldIfPreempted` 경로의 바깥 프레임은 뮤텍스 잠금을 유지하지 않습니다(대기 중 강제 종료되는 스레드의 안쪽 대기 핸들러 프레임 지역 객체만 누수 범위에 남습니다).
* **게스트 스레드 호스트 스택 예약**: 게스트 스레드는 기본적으로 스레드당 **8 MiB**(`Scheduler::kDefaultGuestHostStackReserveBytes`, Linux 주 스레드의 흔한 기본값)의 호스트 스택을 예약합니다. 이는 호스트 호출이 게스트 호출 깊이만큼만 중첩되는 실행 모델을 전제로 한 기본값이며, `SetGuestHostStackReserveBytes()`로 바꿀 수 있습니다(`0`이면 플랫폼 기본값).
* **호스트 동기화 구간 (`Scheduler::ScopedHostWait`)**: 호스트 OS/UI/GPU 동기화 대기(`WaitType::kHostWait`) 동안 게스트 CPU 컨텍스트를 저장해 CPU 슬롯을 내려놓고 복원하며, 이 구간에서는 게스트 메모리·CPU 상태·커널 객체를 건드리지 않습니다.

### 2.9. GE·디스플레이 및 프레임 덤프 계약 (`ge.h`, `display.h`)

* 소비자는 `repsp::hle::ge::Register()`와 `repsp::hle::display::Register(const DisplayHleConfig&)`로 `sceGe_user`와 `sceDisplay` HLE를 등록하고, 종료 시 `repsp::hle::display::Shutdown()`으로 VBlank·SDL 스레드를 정리합니다.
* `GeInterpreter::SetYieldCallback`은 `hle_ge`에서 `Scheduler::YieldIfPreempted()`에 연결되며, 긴 디스플레이 리스트(`RunList`·대형 `DrawPrim` 분할) 실행 중 외부 스레드(오디오·VBlank)에 의해 더 높은 우선순위 게스트 스레드가 깨어나면 선점 양보하고, `hle_ge`는 `running_list_` 상태로 재진입을 방어합니다.
* `DisplayHleConfig::headless`가 `true`이면 SDL 더미 비디오 드라이버로 창 없이 실행합니다(`use_opengl = true`와 함께 쓰면 숨김 창으로 GL 3.3 Core 문맥을 생성). `frame_dump_dir`·`frame_dump_limit`(또는 소비자 환경 변수 `REPSP_FRAME_DUMP`·`REPSP_FRAME_DUMP_LIMIT`)로 `frame_NNNN.bmp`를 기록할 수 있습니다(OpenGL 활성 시 배율 1로 readback).
* 선택적 GE 그리기·텍스처 추적(기본 꺼짐): 환경 변수 `REPSP_GE_TRACE=<디렉터리>`와 `REPSP_GE_TRACE_FRAMES=<시작>-<끝>`(`REPSP_FRAME_DUMP`와 같은 표시 프레임 번호)을 지정하면 해당 구간의 그리기마다 `ge_trace.txt`에 상태 한 줄을 기록하고 고유 텍스처마다 원시 바이트(`.bin`, 텍스처·CLUT)와 디코드 이미지(`.bmp`)를 한 번씩 저장합니다. 꺼져 있으면 플래그 하나만 검사합니다.
* `DisplayHleConfig::use_opengl`·`internal_scale`·`vsync`와 `repsp::gpu::SelectRenderBackend("opengl")`로 OpenGL 3.3 Core 백엔드를 선택할 수 있으며, GL 문맥이 없으면 실패(`-1`)하고 소프트웨어 백엔드를 유지합니다. 모든 GL 호출은 `SdlDisplayBackend`의 UI 스레드에서만 실행됩니다. `gl_backend.cpp`의 내부 뮤텍스(`g_gl.mutex`) 획득은 `LockGl()`을 통하며, UI 스레드가 flush 동안 잠금을 쥐고 있을 때 게스트 스레드는 `Scheduler::ScopedHostWait` 안에서 대기해 게스트 CPU를 다른 게스트 스레드(예: 오디오 스레드)에 양보합니다. 이 뮤텍스는 `runtime::StopRecoverableMutex`라서 GL 구간에서 정지·폴트가 나도 scheduler가 정지 경계에서 풀어 줍니다. 텍스처 캐시는 유효한 게스트 메모리 구간만 디코딩·해시합니다(VRAM 끝에 걸친 텍스처, #91).
* `repsp::hle::ge::FormatStats()`, `repsp::hle::display::FormatStats()`, `repsp::gpu::GetOpenGlStats()`로 디스플레이 리스트·명령·프리미티브·FBP/FBW/PSM·VBlank·GL 통계를 조회합니다.
* 소프트웨어 래스터화기(`SwTri`)는 `kPrimTriangles`를 픽셀 중심 `(x + 0.5, y + 0.5)` 표본과 와인딩 정규화(음수 면적 시 정점 스왑) 기반 top-left fill rule로 평가해 아래쪽/오른쪽 배타 경계 1픽셀 넘침을 방지하며, `ge_probe`가 이를 검증합니다.
* `GeInterpreter`와 `Fragment`는 Color Test(`CTE` `0x27`, `CTEST` `0xD8`, `CREF` `0xD9`, `CMSK` `0xDA`)를 지원해 컬러키 마스킹(`NEVER`/`ALWAYS`/`EQUAL`/`NOTEQUAL`)을 처리합니다.
* **텍스처 필터링·밉맵 (`TFLT` `0xC6`, `TMODE` `0xC2`, `TBP/TBW/TSIZE 0~7`, `TEXLEVEL` `0xC8`)**:
  * `GeInterpreter`는 `TFLT`(축소 bits 0-2, 확대 bits 8-10, bit 0이 선형), `TMODE` 최대 밉맵 레벨(bits 16-18), 레벨 0~7 주소·폭·크기(`0xA0~0xAF`, `0xB8~0xBF`), `TEXLEVEL`(모드 bits 0-1: 자동/고정/기울기, 부호 있는 4.4 bias bits 16-23)을 `DrawState`에 디코드합니다.
  * OpenGL 백엔드는 일반 텍스처를 레벨 0 크기의 정규화 좌표 `texture()`/`textureLod()`와 GL 3.3 샘플러 객체(`glGenSamplers`/`glBindSampler`)로 샘플링하며, 게임이 준 밉맵 레벨(최대 레벨 ≥ 1)을 각 레벨에 업로드하고 해시·캐시·GPU 메모리 계산에 포함합니다. `TEXLEVEL` 자동 모드는 bias를 더하고 고정 모드는 `textureLod`를 쓰며, 기울기 모드는 자동+bias로 근사합니다. 렌더 타깃 텍스처(FBO)는 밉맵·이방성 없이 셰이더에서 2×2 텍셀 bilinear(선형 요청 시) 또는 최근접으로 읽습니다.
  * `TextureFilterMode` 옵션: `kOriginal`은 게임의 `TFLT`와 게임 제공 밉맵을 그대로 따르며(밉맵이 없으면 비-밉맵 필터), `kLinear`는 항상 선형(게임 밉맵이 있으면 `GL_LINEAR_MIPMAP_LINEAR`)을 쓰고, `kAniso2x~kAniso16x`는 `kLinear`에 `GL_TEXTURE_MAX_ANISOTROPY`(지원 범위 제한)를 더하며 게임이 레벨을 주지 않은 텍스처는 `glGenerateMipmap`으로 밉맵을 생성합니다.
  * 소프트웨어 렌더러는 `TFLT`를 따라 선형일 때 2×2 텍셀 중심 bilinear로 샘플링하며 밉맵은 레벨 0만 사용합니다.

### 2.10. 컨트롤러 입력 및 DMAC 계약 (`ctrl.h`, `dmac.h`)

* 소비자는 `repsp::hle::ctrl::Register()`와 `repsp::hle::dmac::Register()`로 `sceCtrl`(3개 NID)과 `sceDmac`(1개 NID) HLE를 등록하고, 종료 시 `Shutdown()`으로 정리합니다.
* `repsp::hle::ctrl::SetInputSource(fn)`을 호출하면 기본 `platform::InputBackend` 폴링 대신 합성/스크립트 입력 공급자 `fn(vcount) -> ControllerState`를 사용할 수 있으며, `nullptr`로 복원할 수 있습니다. `SetButtonFilter(fn)`은 `sceCtrlReadBuffer*`가 게스트에 반환할 버튼 마스크를 게스트 스레드 안에서 가공하며, `SetSampleFilter(fn)`은 샘플마다 버튼 필터 직후에 호출되어 버튼과 아날로그 축(`lx`/`ly`)을 함께 가공합니다(`nullptr`로 해제, `Register()`/`Shutdown()`에서 초기화). 입력 녹화(`--input-record`)에는 필터 전 원시 버튼만 기록됩니다.
* `repsp::hle::ctrl::GetStats()` / `FormatStats()`로 샘플링 주기·모드·생성/읽기 통계를 조회할 수 있습니다. `StartInputRecording(path)` / `StopInputRecording()`은 VBlank 샘플링 시점의 입력 변화를 `--input-script` 호환 텍스트 형식으로 기록하고 크래시 정리 시 안전하게 플러시·종료합니다(`ctrl_probe`로 왕복 검증).

### 2.11. 오디오·SAS·ATRAC 계약 (`audio.h`, `sascore.h`, `atrac.h`)

* 소비자는 `repsp::hle::audio::Register()`(또는 `Register(const AudioHleConfig&)`, 기본 `target_latency_ms = 20`, `REPSP_AUDIO_LATENCY_MS` 재정의 가능), `repsp::hle::sascore::Register()`, `repsp::hle::atrac::Register()`로 32개 오디오 NID(`sceAudio` 6, `sceSasCore` 13, `sceAtrac3plus` 13)를 등록하고 종료 시 각각 `Shutdown()`으로 정리합니다.
* `repsp::platform::AudioBackend::SetPullCallback`은 끌어가기(pull) 모델을 사용합니다. 오디오 시계 스레드(`ClockThreadMain`)가 44.1 kHz 단조 시계로 `128`-프레임 고정 단위로 게스트 채널을 믹싱해 호스트 중간 버퍼(`target_latency_ms`)를 채우고, 실제 장치(`SDL_OpenAudioDeviceStream` 콜백)나 `audio.dummy = true` 헤드리스 시계는 이 중간 버퍼에서 임의 크기로 읽어 가므로 호스트 장치의 pull 크기(예: 441프레임)와 게스트 버퍼 정렬 불일치로 인한 부분 underrun을 막습니다. `WaitType::kAudio`는 `AddExternalWaitSource`/`RemoveExternalWaitSource`를 통해 `VblankClock`과 안전하게 합성됩니다.
* blocking 출력(`sceAudioOutputBlocking`, `sceAudioOutputPannedBlocking`)은 채널 대기열이 `min(kClockQuantumFrames, sample_count)`(128프레임 또는 더 작은 `sample_count`) 이하로 줄어들면 반환합니다(`buf_addr == 0` drain은 그대로 대기열이 `0`이 될 때 반환). 한 블록(`sample_count`) 전체 대신 1 quantum만 남기고 돌려주어 1024샘플 배경음 같은 큰 블록 스트림의 채널 대기열 지연을 줄이고, 지터는 20 ms 중간 버퍼가 흡수합니다.
* `repsp::hle::atrac::SetDecoder(AtracDecoder*)`로 코덱 디코더를 교체할 수 있으며, 기본값은 `SilentDecoder`(PCM 0 출력)입니다. `FormatStats()`는 항상 `"ATRAC decode: silent"`(또는 활성 디코더 이름)와 SAS의 `"reverb=dry only (not mixed)"` 상태를 명시합니다.
* **ATRAC 위치 모델 (`hle_atrac.cpp`)**: 핸들은 `fact` 청크의 `encoder_delay`를 포함한 **원시 샘플 위치(`raw_pos`)**를 유지하며, 열 때 `raw_pos = encoder_delay`(+ `SetStartOffsetMs(int32_t ms)`가 양수이면 그만큼 앞당김·끝 제한, 음수이면 트랙 앞 이월 버퍼에 무음 샘플을 채워 늦춤, 기본 0)로 시작하고 루프가 없으면 `endSample + encoder_delay`에서 종료합니다. `sceAtracDecodeData`는 지연 구간 프레임을 디코드해 코덱 상태를 맞춘 뒤 버리고, 이월 버퍼를 사용해 마지막 블록을 제외하고 항상 `samples_per_frame`(1024/2048) 고정 블록 크기를 유지합니다(스트리밍 데이터 부족 시 0샘플 반환·이월분 보존). 루프 활성 시 `loopEnd + 1`에서 코덱 상태를 초기화하고 `loopStart`부터 같은 호출 안에서 블록을 마저 채워 이음새를 이어 붙입니다(루프와 Reset 계열에는 `SetStartOffsetMs`를 적용하지 않습니다). 외부 위치 인터페이스(`sceAtracResetPlayPosition`, `sceAtracGetBufferInfoForReseting`, `sceAtracGetSoundSample`의 `loopStart`/`loopEnd`)는 `encoder_delay`를 뺀 들리는 샘플 기준을 사용합니다.
* `ModuleMgr` HLE 화이트리스트는 HLE가 제공하는 Sony AV PRX(`sc_sascore.prx`, `audiocodec.prx`, `libatrac3plus.prx`, `videocodec.prx`, `mpegbase.prx`, `mpeg.prx`, `libpsmfplayer.prx`)와, HLE가 내보내기를 구현하지 않지만 로드해도 숨기는 것이 없는 디스크 라이브러리(`psmf.prx`, `libfont.prx`; 그 라이브러리를 import하면 미구현 NID로 멈춘다)에만 성공 핸들을 돌려주고 알 수 없는 PRX는 `kSceKernelErrorPrxTypeUnsupported`(`0x80020148`)로 거부합니다.

### 2.12. 코덱 및 `sceMpeg` 계약 (`codec/`, `mpeg.h`)

* `repsp_codec`은 HLE 모듈 간 직접 링크 없이 공유하는 디코더 계약(`repsp::codec::AtracDecoder`/`SilentDecoder`, `repsp::codec::AvcDecoder`/`BlankAvcDecoder`), 순수 C 플러그인 ABI(`include/repsp/codec/plugin.h`), 그리고 동적 로더(`include/repsp/codec/loader.h`)를 제공합니다. `repsp::hle::atrac::` 이름공간은 하위 호환성을 위해 `using` 별칭으로 `AtracDecoder`/`SilentDecoder`를 유지합니다.
* 선택 옵션 `REPSP_CODEC_FFMPEG=ON`을 켜면 별도 공유 라이브러리 `repsp_codec_ffmpeg`가 빌드되며(`OFF`가 기본값), `libavcodec` ≥ 60(LGPL 공유 빌드)에 동적으로 링크하여 ATRAC3/ATRAC3plus와 H.264를 디코딩합니다. `repsp_platform`은 `DynamicLibrary`(`dynlib.h`)와 오디오 WAV 덤프(`REPSP_AUDIO_DUMP`)를 제공합니다.
* **화면 후처리 셰이더 (`post_shader*.h`)**: OpenGL 3.3 Core 출력 경로는 내장(`none`, `crt`, `scanline`, `fsr`, `scalefx`, `anime4k`) 및 외부 `.glsl`/`.glslp` 셰이더를 조립 시 GL 3.3 Core / GLES 3.0으로 변환하며 `LogicalSize`와 `TextureSize` uniform을 제공합니다. 소비자는 `Initialize` 전에 `SetPostShaderDirectory`·`SetInitialPostShader`를 설정하고 실행 중 `GetPostShaderControl()`로 선택·재로드·파라미터 슬라이더를 구동합니다(GL 문맥이 없으면 `nullptr`). 오류 시 `none`으로 안전하게 폴백합니다.
* 소비자는 `repsp::hle::mpeg::Register()`로 24개 `sceMpeg` NID를 등록하고 종료 시 `repsp::hle::mpeg::Shutdown()`으로 정리합니다.
* `repsp::hle::mpeg::SetAvcDecoder(AvcDecoder*)` 및 `SetAtracDecoder(AtracDecoder*)`로 디코더를 교체할 수 있으며, 기본값은 불투명 검은 프레임(`BlankAvcDecoder`)과 무음(`SilentDecoder`)입니다. `FormatStats()`는 `"AVC decode: blank"`와 `"ATRAC decode: silent"` 및 디코딩·분리 통계를 보고합니다.

### 2.13. `sceUtility` 세이브 데이터 및 메시지 다이얼로그 계약 (`utility.h`)

* 소비자는 `repsp::hle::utility::Register(const Config&)`로 `sceUtility` 8개 NID(`SavedataInitStart/GetStatus/Update/ShutdownStart`, `MsgDialogInitStart/GetStatus/Update/ShutdownStart`)를 등록하고 종료 시 `Shutdown()`으로 정리합니다.
* `Config::save_root`가 비어 있으면 `platform::GetUserDataDirectory("repsp") / "savedata"` 아래에 `<gameName><saveName>/` 슬롯 디렉터리를 두고 평문 세이브 데이터, `ParamSfo::Parse` 호환 `PARAM.SFO`, 보조 자산(`ICON0.PNG`, `ICON1.PMF`, `PIC1.PNG`, `SND0.AT3`)을 임시 파일 교체 방식으로 기록/로드합니다. 기본 모드(`0..8`)와 확장 모드(`12 FILES`, `13 MAKEDATASECURE`, `15 READDATASECURE`, `17 WRITEDATASECURE`, `19 ERASESECURE`, `22 GETSIZE`)를 지원하며, 실기에서 암호화되는 `*SECURE` 파일도 암호화 없이 평문 파일로 저장합니다(실기 세이브 호환은 목표가 아닙니다). 구현되지 않은 savedata 모드는 `platform::RaiseStop`으로 멈춥니다.
* 다이얼로그 UI는 직접 그리지 않으며(`FormatStats()`에 `"dialog UI: not drawn"` 명시), `SetDialogPolicy(DialogPolicy)`로 `Yes/No`/확인 응답을 주입하고 모든 다이얼로그 텍스트·선택지를 `Stats::dialog_records`에 남깁니다. `utility_probe`로 상태 전이, 세이브/로드 왕복, 오류 코드, 미구현 모드 정지, 정책 응답을 검증합니다.

---

# Architecture and Consumer Contract (English)

repsp is a title-agnostic shared runtime library for PSP static recompilation projects. It does not contain any title-specific names, addresses, or logic.

## 1. Layer Architecture

Layers depend strictly downward as shown in the diagram and table above.

## 2. Consumer Contract

### 2.1. CMake Integration
Consumers add repsp via `add_subdirectory(third_party/repsp)` and link against public alias targets (`repsp::platform`, `repsp::module`, `repsp::runtime`, `repsp::codec`, `repsp::gpu`, `repsp::recomp`, `repsp::hle_kernel`, `repsp::hle_ge`, `repsp::hle_display`, `repsp::hle_ctrl`, `repsp::hle_dmac`, `repsp::hle_audio`, `repsp::hle_sascore`, `repsp::hle_atrac`, `repsp::hle_mpeg`, `repsp::hle_utility`).

### 2.2. CPU Register Contract (`guest_cpu.h`)
repsp owns no register file. Consumers register the `repsp_guest_cpu_ops` callback table (including `get_fpr`/`set_fpr` for COP1 float returns) at startup.

### 2.3. Calling Convention Helpers (`recomp_helpers.h`)
`Arg<T>(n)` reads MIPS arguments (0..3 in `$a0..$a3`, 4..7 in `$t0..$t3`, 8+ from stack `$sp`). `Return(v)` writes `$v0` (or `$v0:$v1` for 64-bit values).

### 2.4. C Memory Access
Fast-path and inline memory operations (`repsp_guest_base()`, `repsp_guest_mask()`, `repsp_guest_read*`, `repsp_guest_write*`) are exposed with C linkage.

### 2.5. NID Calling Rules
`repsp_recomp_hle_call(nid)` dispatches to registered handlers, or sets `$v0` to `0x80020002` (`SCE_KERNEL_ERROR_NOTIMPLEMENTED`) and tracks call counts. If `REPSP_STOP_ON_UNIMPLEMENTED=1` or configured on the registry, it invokes `repsp::platform::RaiseStop` to stop the innermost `GuardedRun`.

### 2.6. Executable Module Loader Contract (`prx.h`, `prx_loader.h`)
Validates and lays out both relocatable PSP PRX (`e_type 0xFFA0`) modules and fixed-address `ET_EXEC` (`e_type 2`) executables:
* `repsp::module::ParsePrx`: Parses ELF headers, segments, module info, and import/export tables without modifying memory and returns `LoadedPrx`. PRX applies `SHT_PRXRELOC` relocations to `base`; `ET_EXEC` applies no relocations and requires `base` to match its lowest `PT_LOAD` `p_vaddr`.
* `repsp::module::RelocateToBuffer`: Lays out segments relative to `base` into a byte buffer (applying PRX relocations, or copying `ET_EXEC` segments at their link addresses) for byte-level cross-checking against independent implementations.
* `repsp::runtime::LoadPrx`: Copies the resulting buffer into `GuestMemory` at `base`, zeroes BSS, and verifies the range is inside committed guest memory.

### 2.7. Guarded Run and Stop Contract (`guarded_run.h`)
Provides guarded execution for catching hardware faults and explicit stop requests (dispatch misses, unimplemented NIDs/instructions):
* `GuardedRun(fn)`: Executes function within guarded context, returning `GuardedRunResult` (`succeeded`, `stopped`, `stop_reason`).
* `repsp::platform::RaiseStop(reason)` and C API `repsp_raise_stop(reason)`: Stops the innermost active `GuardedRun` and records `stop_reason`. Implemented via custom SEH exception (`0xE0000001`) on Win32 and per-thread `siglongjmp` on Linux.
* **Constraint**: No C++ frames with destructors may reside between the caller of `RaiseStop` and the enclosing `GuardedRun` frame, as SEH/`siglongjmp` unwinding does not run non-trivial C++ destructors. Guest execution stacks must consist of pure C calling conventions.
* **Crash Handler and Run Log (`crash_handler.h`, `exec_history.h`)**: `InstallCrashHandler(const CrashConfig&)` hooks Win32 SEH (`SetUnhandledExceptionFilter`), POSIX signals (`SIGSEGV`, `SIGABRT`, `SIGFPE`, `SIGILL`, `SIGBUS`), `std::set_terminate`, and `SIGABRT` to write a crash report (`crash_report_*.txt`) and minidump (`crash_dump_*.dmp`) before passing to the original termination path. `SetCrashReportExtra`, `SetCrashGuestMemoryRange`, `RegisterCrashCleanupCallback`, `SetLogFile`/`FlushLogFile`/`CloseLogFile`, `RegisterRuntimeCrashProvider`, and `NoteGuestEntry` attach runtime history (including `stop_reason` and `scheduler_mutex_owner_*`) and app context. Verified across 6 termination kinds by `crash_probe`.

### 2.8. Kernel Configuration and Scheduler Contract (`kernel.h`, `scheduler.h`)

Consumers configure VFS mounts and reserve the loaded module image range via `repsp::hle::kernel::Register(const KernelConfig&)`. A `KernelMount::host_path` that is a regular file is opened as an ISO9660 image (`repsp::module::IsoImage`, `include/repsp/module/iso9660.h`) and mounted read-only (on failure the error is logged and the device stays unmounted); folders mount as host folders (#82). `runtime::Vfs::ResolveNode` returns a host path or an image entry, handled by `sceIoOpen`/`Read`/`Lseek`/`Close` (sync and async), `sceIoGetstat` (zero time fields for image entries) and `sceKernelLoadModule`; the existing `Vfs::Resolve` returns `kNotHostPath` on image mounts. `sce_lbn<lbn>_size<size>` paths on `disc0:`/`umd0:` (`0x` hex or decimal) open `size` bytes from sector `lbn` of the image as a file, and are `ENOENT` on folder mounts. Consumers can read the executable and `PARAM.SFO` with `IsoImage::ReadWholeFile`. Consumers then create the initial entry thread and run the single-core baton scheduler via `repsp::runtime::GetScheduler().Run(entry_uid)`. Worker-thread `RaiseStop` or hardware faults are caught per-worker, joined cleanly, and re-raised on the caller's outer `GuardedRun`. `REPSP_HLE_TRACE=1` and `REPSP_HLE_TRACE_LIMIT` control call tracing, `REPSP_SCHED_STATS=1` (or `SetWakeLatencyProfiling(true)`) records per-cause/priority wake latency (`FormatWakeLatencyStats()`), and `PrintKernelSummary()` prints call counts, threads, open files, and partition blocks.
* **Stop/wait stack & lock contract**: `NidRegistry::Invoke` keeps no owning objects (`std::function`, `std::string`) on the stack while calling `handler()`, and all outer frames across `RaiseStop`/`WaitCurrent`/`YieldIfPreempted` hold no mutex locks (only local objects inside an inner waiting handler frame may be leaked if a blocked thread is force-terminated).
* **Interrupt delivery and safe-point contract**: Queued interrupts (`Scheduler::QueueInterrupt`) are delivered at safe points using the dedicated 16 KiB kernel interrupt stack (`0x08010000`). Blocking waits or explicit yields inside an interrupt handler trigger `RaiseStop`. `Scheduler::Poll()` delivers pending interrupts, expires elapsed timed waits (`ExpireTimedWaitsLocked`, skipping the clock read when no timed waiters exist), and calls `YieldIfPreempted()`.
* **Thread-context guest calls**: `Scheduler::CallGuestFunction(entry, a0, a1, a2, a3)` saves/restores registers on the running guest thread, invokes a guest function (such as the `sceMpegRingbufferPut` callback) in normal thread context so blocking waits work normally, and returns `$v0`.
* **Guest thread host stack reservation**: Guest threads reserve **8 MiB** of host stack per thread by default (`Scheduler::kDefaultGuestHostStackReserveBytes`, matching the typical Linux main-thread default). This assumes an execution model where host calls nest only as deep as guest calls, and can be overridden via `SetGuestHostStackReserveBytes()` (`0` selects the platform default).
* **Host synchronization wait (`Scheduler::ScopedHostWait`)**: Temporarily saves guest CPU context and releases the CPU slot under `WaitType::kHostWait` across blocking host OS/UI/GPU waits; code inside this scope must not touch guest memory, guest CPU state, or kernel objects.

### 2.9. GE, Display, and Frame Dump Contract (`ge.h`, `display.h`)

Consumers register `repsp::hle::ge::Register()` and `repsp::hle::display::Register(const DisplayHleConfig&)` and call `repsp::hle::display::Shutdown()` on exit (`display` subscribes to the shared runtime `VblankClock`). `hle_ge` wires `GeInterpreter::SetYieldCallback` to `Scheduler::YieldIfPreempted()` so long display lists and chunked `DrawPrim` calls yield to higher-priority threads woken externally while guarding against list queue re-entry. `headless = true` runs with the SDL dummy video driver (or a hidden GL 3.3 Core window when `use_opengl = true`); `frame_dump_dir` / `frame_dump_limit` write `frame_NNNN.bmp` dumps (reading back at scale 1 on OpenGL targets); optional GE draw and texture tracing (off by default, single flag check) is controlled by `REPSP_GE_TRACE=<dir>` and `REPSP_GE_TRACE_FRAMES=<first>-<last>` (presented frame numbering matching `REPSP_FRAME_DUMP`), writing one line per draw to `ge_trace.txt` and raw `.bin` + decoded `.bmp` once per unique texture; `FormatStats()` and `GetOpenGlStats()` expose GE, Display, and OpenGL counters. `SelectRenderBackend("opengl")` activates the OpenGL 3.3 Core backend when a GL context is present on the UI thread (returning `-1` and keeping `software` otherwise), and all GL calls execute strictly on `SdlDisplayBackend`'s UI thread. Acquiring `g_gl.mutex` inside `gl_backend.cpp` goes through `LockGl()`, which waits inside `Scheduler::ScopedHostWait` on contention so guest threads release the guest CPU to other guest threads (such as audio threads) while the UI thread holds the lock across a flush. The mutex is a `runtime::StopRecoverableMutex`, so a stop or fault inside a GL section is released by the scheduler at the stop boundary; the texture cache decodes and hashes only the valid guest-memory part of a texture range (textures running past the end of VRAM, #91). Both backends share `src/gpu/texture_decode.cpp`. The `kPrimTriangles` software rasterizer (`SwTri`) samples pixel centers `(x + 0.5, y + 0.5)` with winding-normalized top-left fill rule evaluation to prevent 1-pixel spills past exclusive bottom/right quad edges, and `GeInterpreter`/`Fragment` evaluate Color Test (`CTE` `0x27`, `CTEST` `0xD8`, `CREF` `0xD9`, `CMSK` `0xDA`), verified by `ge_probe` and `gl_probe`. `GeInterpreter` also decodes `TFLT` (`0xC6`, minify bits 0-2, magnify bits 8-10, bit 0 = linear), `TMODE` (`0xC2`, max mip level bits 16-18), mip levels 0-7 (`TBP/TBW/TSIZE`), and `TEXLEVEL` (`0xC8`, auto/const/slope mode bits 0-1 and signed 4.4 bias bits 16-23). The OpenGL backend samples regular textures via normalized `texture()`/`textureLod()` with GL 3.3 sampler objects, uploads game-supplied mip levels (included in cache key, content hash, and GPU memory accounting), approximates slope mode as auto + bias, and reads render-to-texture FBOs with shader 2×2 bilinear when linear is requested (no mipmaps/anisotropy). `TextureFilterMode::kOriginal` follows `TFLT` and game-supplied mipmaps (falling back to non-mipmap filters when no mip levels exist), `kLinear` always uses linear (`GL_LINEAR_MIPMAP_LINEAR` when mipmaps exist), and `kAniso2x..16x` adds `GL_TEXTURE_MAX_ANISOTROPY` (clamped to hardware support) while generating mipmaps via `glGenerateMipmap` for single-level textures. The software renderer follows `TFLT` with texel-centered 2×2 bilinear sampling on level 0.

### 2.10. Controller Input and DMAC Contract (`ctrl.h`, `dmac.h`)

Consumers register `repsp::hle::ctrl::Register()` and `repsp::hle::dmac::Register()` for `sceCtrl` (3 NIDs) and `sceDmac` (`sceDmacMemcpy`), and call `Shutdown()` on exit. `repsp::hle::ctrl::SetInputSource(fn)` injects a custom `fn(vcount) -> ControllerState` source instead of polling `platform::InputBackend` (pass `nullptr` to restore), and `SetButtonFilter(fn)` transforms the button mask returned by `sceCtrlReadBuffer*` on the calling guest thread, and `SetSampleFilter(fn)` runs per sample immediately after the button filter so consumers can transform both buttons and analog axes (`lx`/`ly`) (pass `nullptr` to clear; reset on `Register()`/`Shutdown()`), while keeping input recording (`--input-record`) on pre-filter human presses. `repsp::hle::ctrl::GetStats()` / `FormatStats()` expose sampling cycle/mode and sample counters. `StartInputRecording(path)` / `StopInputRecording()` record button changes at VBlank sampling points in `--input-script`-compatible format and flush cleanly via crash cleanup (`ctrl_probe` round-trip verified).

### 2.11. Audio, SAS Synthesizer, and ATRAC Contract (`audio.h`, `sascore.h`, `atrac.h`)

Consumers register `repsp::hle::audio::Register()` (or `Register(const AudioHleConfig&)`, default `target_latency_ms = 20`, overridable via `REPSP_AUDIO_LATENCY_MS`), `repsp::hle::sascore::Register()`, and `repsp::hle::atrac::Register()` for 32 audio NIDs (`sceAudio` 6, `sceSasCore` 13, `sceAtrac3plus` 13) and call `Shutdown()` on exit. A steady-clock `128`-frame mixing thread feeds a host-side intermediate buffer (`target_latency_ms`) from guest channels while `platform::AudioBackend::SetPullCallback` drains arbitrary host callback sizes (e.g. 441 frames) or dummy pacing from that buffer, avoiding partial underruns from host/guest block misalignment and composing `WaitType::kAudio` with `VblankClock` via `AddExternalWaitSource`/`RemoveExternalWaitSource`. Blocking outputs (`sceAudioOutput*Blocking`) release once the channel queue holds at most `min(kClockQuantumFrames, sample_count)` frames (128 frames, or `sample_count` when smaller), while `buf_addr == 0` drains still wait until empty; releasing at one quantum instead of a full `sample_count` block keeps large-block stream (e.g. 1024-sample BGM) queue latency low while the 20 ms intermediate buffer absorbs producer jitter. `repsp::hle::atrac::SetDecoder(AtracDecoder*)` swaps the codec decoder (defaulting to `SilentDecoder`), and `FormatStats()` explicitly reports `"ATRAC decode: silent"` and SAS `"reverb=dry only (not mixed)"`. ATRAC handles track raw sample position (`raw_pos`, starting at `encoder_delay` from `fact`; `SetStartOffsetMs(int32_t ms)` advances `raw_pos` when positive, capped at the end, or prepends silence into the carry buffer when negative, default 0; ending at `endSample + encoder_delay`), discard decoded pre-delay samples while keeping codec state warm, maintain fixed `samples_per_frame` output blocks via a per-handle carry buffer (preserving carried samples across streaming shortages), splice active loops from `loopEnd + 1` back to `loopStart` within the same decode call after resetting codec state (loops and resets ignore `SetStartOffsetMs`), and expose audible (raw minus `encoder_delay`) positions on `sceAtracGetSoundSample`/`sceAtracResetPlayPosition`/`sceAtracGetBufferInfoForReseting`. `ModuleMgr` whitelists HLE-backed Sony AV PRXs (including `libpsmfplayer.prx`), plus disc libraries whose exports HLE does not implement but whose loading hides nothing (`psmf.prx`, `libfont.prx`; importing them stops on unimplemented NIDs), and rejects unknown PRXs with `kSceKernelErrorPrxTypeUnsupported` (`0x80020148`).

### 2.12. Codec and `sceMpeg` Contract (`codec/`, `mpeg.h`)

`repsp_codec` holds shared decoder contracts (`repsp::codec::AtracDecoder`/`SilentDecoder`, `repsp::codec::AvcDecoder`/`BlankAvcDecoder`), the pure-C plugin ABI (`include/repsp/codec/plugin.h`), and the dynamic loader (`include/repsp/codec/loader.h`) so HLE modules never link each other (`repsp::hle::atrac::` exposes `using` aliases for compatibility). When `REPSP_CODEC_FFMPEG=ON` (default `OFF`), the optional shared library `repsp_codec_ffmpeg` links dynamically against an LGPL `libavcodec` >= 60 build. `repsp_platform` provides `DynamicLibrary` (`dynlib.h`) and optional WAV capture (`REPSP_AUDIO_DUMP`). Consumers register the 24 `sceMpeg` NIDs with `repsp::hle::mpeg::Register()` and tear down with `Shutdown()`. `SetAvcDecoder`/`SetAtracDecoder` swap decoders (defaulting to `BlankAvcDecoder` opaque black frames and `SilentDecoder` silence); `FormatStats()` reports `"AVC decode: blank"`, `"ATRAC decode: silent"`, and demux/decode counts.

### 2.13. `sceUtility` Savedata and MsgDialog Contract (`utility.h`)

Consumers register the 8 `sceUtility` NIDs (`Savedata*` and `MsgDialog*`) via `repsp::hle::utility::Register(const Config&)` and tear down with `Shutdown()`. Slots are stored under `Config::save_root` (defaulting to `GetUserDataDirectory("repsp") / "savedata"`) using unencrypted payloads, `ParamSfo::Parse`-compatible `PARAM.SFO`, auxiliary media files, and atomic `.tmp` renames. Both standard modes (`0..8`) and extended modes (`12 FILES`, `13 MAKEDATASECURE`, `15 READDATASECURE`, `17 WRITEDATASECURE`, `19 ERASESECURE`, `22 GETSIZE`) are supported; `*SECURE` files are stored as plain unencrypted files (hardware save compatibility is not a goal). Unimplemented modes stop via `RaiseStop`. Dialog UI is not drawn (`FormatStats()` reports `"dialog UI: not drawn"`); `SetDialogPolicy(DialogPolicy)` handles prompt answers while recording every dialog in `Stats::dialog_records`. `utility_probe` verifies transitions, round-trip I/O, errors, unimplemented mode stops, and policy callbacks.

### 2.14. UMD Swap Host API (`umd.h`) & Link-Disc Kernel HLE

`include/repsp/hle/umd.h` exposes `repsp::hle::umd::IsReplacePermitted()`, `GetDriveStat()`, `EjectDisc()`, `InsertDisc(disc_root)` (a folder or an ISO image file), and `SetReadyDelayMs(ms)` (thread-safe for host/UI and guest threads). Replacement starts prohibited and is toggled by `sceUmdReplacePermit`/`Prohibit`. Ejecting unmounts `disc0:`/`umd0:` (`NOT_PRESENT`, `0x01`) and causes `disc0:`/`umd0:` opens and reads on stale handles to fail with `SCE_ERROR_ERRNO_ENODEV`. Inserting remounts to `disc_root`, enters `PRESENT|CHANGED`, and transitions to `0x32` (`READY`) after the configured delay (default 500 ms; hardware timing is unsourced), waking `sceUmdWaitDriveStat*` waiters. Every state change notifies the one callback registered with `sceUmdRegisterUMDCallBack`, with the new state as its argument; `sceUmdWaitDriveStatCB` runs callbacks while it waits. `IoFileMgrForUser::sceIoDevctl` supports `ms0:` free-space query `0x02425818` (clamped to 1 GiB so signed 32-bit byte products never overflow), and `sceSuspendForUser::sceKernelVolatileMemTryLock`/`Unlock` manage locking of the 4 MiB volatile memory region at `0x08400000`.

### 2.14. Overlay, Shortcuts, and Display/GL Options (`overlay.h`, `display.h`, `render_backend.h`)

* **Overlay Contract (`overlay.h`)**: `repsp_platform` links Dear ImGui (`v1.93.0`, `imgui_impl_sdl3` + `imgui_impl_opengl3`) and creates the ImGui context only for visible OpenGL windows (`--headless` and the software renderer never initialize ImGui or invoke the builder). Consumers register `SetOverlayBuilder(fn)` to draw widgets on the UI thread immediately before `SDL_GL_SwapWindow`. `Tab` and gamepad `LT+RT+Y` toggle `OverlayVisible()` (OpenGL only), withholding game input while open; gamepad `LT+RT+L3+R3` held 1 s requests quit on both OpenGL and software renderers via the same close path, and `Y`/`L3`/`R3` are withheld from game input while `LT+RT` are held (> 16384).
* **Window Title and Shortcuts (`display.h`)**: Titles follow `<app title> - OpenGL <major>.<minor> - FPS : <n.n>` (or `- Software - FPS : <n.n>`) set via `SetDisplayTitle()` and updated exclusively on the UI thread from actual present counts. `Alt+1..6` resizes the window (`480x272` × 1..6), `Alt+Enter` or double-click outside open overlay windows toggles borderless fullscreen, and `Ctrl+1..8` invokes `SetRenderScaleCallback` for internal render scaling. Keyboard events with `Alt` or `Ctrl` held are blocked from reaching game input.
* **Display and GL Options (`display.h`, `render_backend.h`)**: Runtime-changeable options cover window scale, borderless fullscreen, VSync (`VsyncMode::kOff/kOn/kAdaptive`), aspect ratio (`AspectMode::kOriginal/kStretch/kInteger`), output filter (`OutputFilter::kNearest/kLinear`), internal render scale (`1..8`), MSAA (`SetMsaaSamples` with automatic fallback to `GL_MAX_SAMPLES` and `glBlitFramebuffer` resolve before render-to-texture sampling/present), and texture filtering (`TextureFilterMode::kOriginal/kLinear/kAniso2x..16x`). Telemetry sources expose `GetDisplayFps()`, `GetDisplayGlInfo()`, `GetProcessMemoryBytes()`, and `GetGpuMemoryInfo()`.
* **Post-Processing Screen Shaders (`post_shader*.h`)**: The OpenGL 3.3 Core present path supports embedded (`none`, `crt`, `scanline`, `fsr`, `scalefx`, `anime4k`) and external `.glsl`/`.glslp` shaders translated at assembly time for GL 3.3 Core / GLES 3.0 with `LogicalSize` and `TextureSize` uniforms. Consumers configure `SetPostShaderDirectory` and `SetInitialPostShader` before `Initialize` and drive runtime selection, reload, and `#pragma parameter` sliders via `GetPostShaderControl()` (returning `nullptr` when no GL context is active). Failures fall back cleanly to `none` with `last_error()`.
