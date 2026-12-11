# modified — 주 실험의 기준과 재현 방법

[수정 버전: modified.cpp](modified.cpp) · [CXL 추가: modified_cxl.cpp](modified_cxl.cpp) · [실측 원자료: modified.json](results/modified.json) · [original 비교·보관 기록](original.md)

`modified.cpp`는 이전에 동기화·entry 크기·epoch 갱신을 수정했던 버전이다.
과거 **+19.02%는 이 버전의 페이지 교대 배치 실험**에서 나왔다.
CXL을 연결하기 전 코드가 `modified.cpp`, 연결한 코드가 `modified_cxl.cpp`다.
아래 성능 결과는 **`modified_cxl.cpp`**의 측정값이며, 순수 modified의 결과가 아니다.
0~100% 측정에는 original_cxl과 같은 2 MiB 구간 배치를 연결했다.

## 기준으로 삼는 결과와 주장 범위

앞으로의 기준은 **`modified_cxl`의 수정된 동기화 루프**다. build/run에서 버전을 생략해도 이 버전을 선택한다.
기준 조건은 **16 entries, 32 workers, NONE, read 50%, ballast 8 GiB, table CXL**이다.
ballast의 CXL 비율만 0%에서 50%로 바꿨을 때 다음 개선이 관측됐다.

- 2 MiB 구간 배치: 56.122 → 66.982 Mops/s, **+19.35%**. 조건당 30초·1회.
- 4 KiB 페이지 교대 배치: **+19.02%**. 조건당 30초·5회의 라운드별 변화율 평균.

이를 근거로 **이 modified workload와 설정에서 ballast를 일부 CXL에 배치했을 때 성능 향상이 관측됐다**고 정리한다.
원본 코드에 그대로 적용되는 효과나 cache coherence가 개선의 원인이라는 결론까지 확장하지 않는다.
+19.35%는 modified 자체의 0% 대비이며 original보다 빠르다는 뜻은 아니다.
기존 측정은 런타임 통합 전 실행 파일의 결과다. 이번 구조 변경에서는 worker와 배치 동작을 확인하며,
성능 수치는 새로 측정한 값으로 바꾸지 않는다.

## 이번 0~100% 결과

**50%에서 66.982 Mops/s로 가장 높게 관측됐으며, 0%의 56.122 대비 +19.35%였다.**

| Ballast CXL | modified_cxl (Mops/s) | 자체 0% 대비 |
|---:|---:|---:|
| 0% | 56.122 | +0.00% |
| 10% | 60.311 | +7.46% |
| 20% | 60.932 | +8.57% |
| 30% | 62.877 | +12.04% |
| 40% | 64.791 | +15.45% |
| 50% | 66.982 | +19.35% |
| 60% | 64.727 | +15.33% |
| 70% | 57.126 | +1.79% |
| 80% | 50.109 | -10.71% |
| 90% | 44.140 | -21.35% |
| 100% | 39.982 | -28.76% |

original과 나란히 놓은 표는 [original 비교 기록](original.md)에 있다.
0~70%에서는 original의 절대 처리량이 높았고, 80~100%에서는 modified가 15.81~26.51% 높았다.
modified 자체는 80%부터 0%보다 느려졌지만, 이 구간의 original보다 감소 폭이 작았다.

이번 설정은 **32 workers, 16 entries, 8 GiB ballast, read 50%, noise=0, 각 30초**,
CPU/local node 0·CXL node 2·table CXL 고정이다. 배치는 original과 동일한 512-page(2 MiB) 구간 방식이다.
0→100% 순서로 각 1회씩 총 11회 실행했고 재시도는 없었다.
동시 CPU 부하가 기록된 조건은 없었고 실제 CXL 페이지 수는 목표의 1페이지 이내였다.
original은 보존된 기존 결과를 사용했으므로 두 버전은 서로 다른 시각에 측정했다.
조건당 1회 관측으로 최적 비율이나 반복 측정의 유의성을 확정하지 않는다.

아래 과거 +19.02%는 **페이지 교대 배치·5회 평균**이고, 이번 +19.35%는 **2 MiB 구간 배치·1회 결과**다.
서로 다른 실험으로 보관하며 합산하지 않는다.

## original과 다른 점

| 항목 | 순수 `original.cpp` | 순수 `modified.cpp` |
|---|---|---|
| 읽기 | 원본의 volatile 접근과 버전 비교 | atomic load, 잠금/버전 변경 시 재시도 |
| 쓰기 | 원본 `__sync` CAS 경로 | 이미 잠긴 상태를 제외하고 CAS, atomic store로 공개 |
| entry 크기 | 32 bytes | 측정 빌드에서 64 bytes |
| epoch 갱신 | `fetch_add` | 측정 빌드에서 `store` |
| read 비율 임계값 | `uint32_t` | `uint64_t` — 100% 설정의 넘침 수정; 이번 50%에는 차이 없음 |
| 쓰기 횟수 집계 | 없음 | 워커에서 `writes`를 집계하고 측정 후 버전 합과 비교 |
| 결과 출력·입력 처리 | 원본 처리 | 시간 소수점 6자리, 입력 범위 검사, 측정 후 페이지 위치 출력 |

`build.py`는 modified를 `ARBITER_MICRO_ENTRY_BYTES=64`, `ARBITER_MICRO_EPOCH_STORE=1`로 빌드한다.
16 entries의 table은 original에서 512 B, modified에서 1,024 B다.
64 B entry는 인접 entry끼리 같은 64 B 캐시라인을 공유하는 것을 없앤다.

워커에서 바뀐 동작은 다음과 같다.

- **읽기:** original은 `status → value → status`를 한 번 읽고 버전이 달라지면 누적값을 조정한다.
  modified는 `__atomic_load_n`으로 읽고, 잠금이 풀리고 전후 버전이 같아질 때까지 재시도한 값만 누적한다.
- **쓰기:** original의 CAS는 이미 잠긴 값을 읽었을 때 `CAS(locked, locked)`도 성공할 수 있다.
  modified는 잠금 비트가 없는 상태에서만 `__atomic_compare_exchange_n`을 시도하고,
  `value`와 증가한 `status`를 release store로 공개한다. 잠금 대기에는 `pause`를 사용한다.
- **Epoch:** original의 매 연산 `fetch_add(1)`을 modified에서는 `store(ops + k + 1)`로 바꿨다.
  각 워커만 자신의 카운터를 쓰므로 진행량을 게시하면서 원자적 read-modify-write 비용을 줄인다.

추가로 noise 스레드의 접근도 atomic으로 바꿨지만, 이번 실험은 noise=0이므로 실행하지 않는다.
이 변경들은 처리량뿐 아니라 한 연산이 수행하는 일도 바꾼다.
따라서 두 버전의 처리량 차이 전체를 atomic load 하나의 영향으로 해석할 수 없다.

## modified → modified_cxl에서 추가한 것

- `init_table`: 일반 `new[]` 대신 site 4(table)·site 5(ballast)의 `arbiter_new_site`에 placement new를 적용한다.
- `free_table`: 일반 `delete[]` 대신 해당 allocator의 해제 함수를 호출한다.
- 초기화 전에 local/CXL/table node, ballast 비율과 배치 구간을 설정한다.
- CLI의 `--ballast-cxl-percent`, `--stripe-pages` 등과 측정 전후 페이지 위치 조회를 추가한다.

**modified와 modified_cxl의 `victim_thread`는 동일하다.**
이번 파일 분리에서도 워커를 바꾸지 않았으며, 두 파일의 정규화한 명령어도 일치한다.
0~100% 측정을 위해 앞서 추가했던 `--stripe-pages` 옵션은 modified_cxl에만 있다.
할당과 site별 배치는 [Arbiter runtime API](../../runtime/include/arbiter_runtime_site.h)를 호출한다.
`support.h`에 있던 runtime 복사본은 삭제했다. 비율 배치 API는 실제 [runtime 구현](../../runtime/src/arbiter_jemalloc_arena.cpp)에 있다.
실험 전용 [experiment.h](experiment.h)에는 설정과 페이지 조회, original의 할당 연결만 남겼다.
`build.py`는 `runtime/src/arbiter_runtime_site.cpp`와 `runtime/src/arbiter_jemalloc_arena.cpp`를 컴파일해
`libarbiter_runtime.a`로 링크한다. 의존 방향은 **microbenchmark → Arbiter runtime**이며 runtime은 실험 경로를 참조하지 않는다.

## 이전 실측 결과

2026-12-11 측정. 모든 행에서 **32 workers, ballast 8 GiB, read 50%, noise 없음**,
CPU/일반 메모리 node 0, CXL node 2, **table은 항상 CXL**이다.
entry 개수와 ballast의 CXL 비율을 아래처럼 바꿨다.

| Entries | 비교한 ballast CXL 비율 | 0% 평균 (Mops/s) | 변경 후 평균 (Mops/s) | 변화율 | 측정 횟수 |
|---:|---:|---:|---:|---:|---|
| 16 | 0% → 50% | 58.549 | 69.648 | **+19.02%** | 조건당 30초 × 5회 |
| 16 | 0% → 100% | 58.408 | 40.283 | −30.99% | 조건당 20초 × 3회 |
| 256 | 0% → 50% | 532.162 | 127.404 | −76.06% | 조건당 20초 × 3회 |

변화율은 **같은 라운드의 `(변경 후 / 0% − 1) × 100`을 계산한 뒤 평균**한 값이다.
각 행은 독립적으로 측정했으므로 0% 평균도 별개다. 16 entries·50% 조건은 5개 라운드 모두 증가했다.
총 22회 측정의 명령·로그·실제 페이지 배치를 원자료에 보존했다.

50% 배치는 `MPOL_INTERLEAVE`로 **4 KiB 페이지를 local/CXL에 교대로 배정**한다.
확률적으로 배열 전체를 한쪽에 배정하는 방식이 아니다. 0%는 ballast 전체 local, 100%는 전체 CXL이다.
이번 두 버전의 10% 간격 실험에 사용한 2 MiB 구간 배치와 구별해야 한다.

관측 결과는 **작은 table(16 entries)과 ballast 50%라는 조합에서 개선됐다**는 것이다.
ballast를 모두 CXL로 보내거나 256 entries로 늘린 경우에는 오히려 느려졌다.
이 결과만으로 성능 변화의 하드웨어 원인을 확정할 수는 없다.

## 실행

저장소 루트에서 실행한다. C++17 컴파일러(기존 측정은 Clang 18), jemalloc·libnuma 개발 라이브러리,
`numactl`, `ar`, `objdump`, 사용자 systemd가 필요하다. 기본 CPU/local node는 0, CXL node는 2다.
Arbiter compiler/plugin을 빌드할 필요 없이 실제 runtime 소스만 빌드해서 링크한다.

```sh
python3 experiments/microbenchmark/build.py modified_cxl
python3 experiments/microbenchmark/run.py modified_cxl --entries 16 --workers 32 --mode none --table-placement cxl --percent 0 50 --duration 10 --rounds 1
```

위 명령은 10초 확인용이며 저장된 +19.35%의 30초 조건을 다시 실행하려면 `--duration 30`을 쓴다.
모든 옵션을 명시하지 않았을 때 두 `_cxl` 버전의 기본값은 **0, 10, …, 100% 각각 30초·1회**, 512-page 구간 배치다.
자동 재시도는 없다. 원본 결과를 다시 돌리려면 같은 명령에서 버전만 `original_cxl`로 바꾼다.
이번 비교에는 보존해 둔 original_cxl의 1회씩 측정값을 사용한다.
순수 modified는 `build.py modified`, `run.py modified`로 별도로 빌드·실행한다.
순수 버전은 기본적으로 두 배열 모두 local에 놓이므로 modified_cxl의 ballast 0% 조건과도 구별한다.

### Table 위치와 ballast 비율은 독립 옵션

| 설정 | Table | Ballast |
|---|---|---|
| `--table-placement cxl --percent 0` | 전체 CXL | 전체 DRAM |
| `--table-placement cxl --percent 50` | 전체 CXL | 약 50% CXL |
| `--table-placement dram --percent 0` | 전체 DRAM | 전체 DRAM |
| `--table-placement dram --percent 50` | 전체 DRAM | 약 50% CXL |

`--table-placement`의 기본값은 CXL 버전에서 `cxl`이다.
기존 `--table-node 0` / `--table-node 2`도 지원하지만 두 선택 옵션은 동시에 쓰지 않는다.
`dram`은 지정된 `--local-node`, `cxl`은 지정된 `--cxl-node`로 해석한다.
original_cxl에서도 같은 옵션을 사용할 수 있다. 순수 버전에는 DRAM만 허용한다.

```sh
python3 experiments/microbenchmark/run.py modified_cxl --table-placement dram --entries 16 --workers 32 --mode none --percent 0 50 --duration 10 --rounds 1
```

이 설정의 성능 향상은 아직 측정하지 않았다. 기존 +19.35%는 table CXL 조건의 결과다.
`--mode none|spin|maint|combined`, `--noise N`, `--workers N`도 스크립트에서 지정한다.
기준 조건은 NONE이며 이때 noise는 0이다.

과거의 페이지 교대 배치를 선택하려면 `--stripe-pages 0`을 명시한다.
이 모드에서는 0/50/100%를 지원하며, 아래 명령도 기본적으로 조건당 1회씩만 실행한다.

```sh
python3 experiments/microbenchmark/run.py modified_cxl --stripe-pages 0 --percent 0 50
python3 experiments/microbenchmark/run.py modified_cxl --stripe-pages 0 --entries 256 --percent 0 50 --duration 20
python3 experiments/microbenchmark/run.py modified_cxl --stripe-pages 0 --entries 16 --percent 0 100 --duration 20
```

과거와 같은 반복 횟수가 필요할 때만 명시적으로 `--rounds 5` 또는 `--rounds 3`을 추가한다.
`--dry-run`은 설정만 출력한다. 새 실행은 `build/runs/`에 JSON 한 개를 남긴다.
실측 원자료는 `results/modified.json`에 묶었다: `sweep`은 이번 11회,
`confirmation`·`boundaries`는 과거 22회다. 명령·설정·로그·호스트 상태를 함께 보존했다.
각 실험의 빌드 해시와 경로는 당시 측정본의 기록이다.

## Runtime 연결 확인

네 버전의 빌드와 각 baseline/CXL 쌍의 worker 명령어 일치를 확인했다.
Arbiter의 기존 할당·해제·NUMA·실패 처리 검사 및 site별 비율·상한·중복 설정 검사를 통과했다.
실험 디렉터리에 대한 참조 없이 Arbiter의 CMake `arbiter_runtime` target도 빌드된다.

실제 페이지 위치는 modified_cxl의 table DRAM/CXL × ballast 0/50/100%,
original_cxl의 table DRAM·ballast 50%, 순수 modified의 DRAM 배치로 확인했다.
각 실행은 **1초, 2 workers, ballast 64 MiB**의 동작 확인이며 성능 비교에 사용하지 않는다.
확인 로그는 버전별 JSON의 `runtime_integration_validation`에 기존 실측과 분리해 보존했다.
