# 원본 Microbenchmark의 allocation만 변경한 실험

최신 [0~100% 단일 실행 비교](SWEEP_RESULTS.md)는 **40%에서 +1.32%**, 80/90/100%에서 각각 **−46.50% / −50.41% / −53.37%**였다. 각 비율 30초 × 1회이며, 모든 비교는 이번 sweep의 0%를 기준으로 한다.

현재 실험은 **제공된 원문을 그대로 실행하고 메모리 할당·해제 연결만 변경**한다. `original`과 `baseline`은 byte 단위로 같고, `modified`의 차이는 헤더 한 줄과 할당·해제 네 문장뿐이다. 결과는 [RESULTS.md](RESULTS.md)에 기록한다.

원본 루프로 다시 측정한 16-entry·8 GiB·32-worker 조건은 ballast 0% **75.751 Mops/s**, 50% **74.288 Mops/s**, 쌍별 평균 **−1.92%**였다(30초 × 5쌍). 이전의 향상은 이번 원본 설정에서 재현되지 않았다.

이전 동기화 수정 버전의 +19.02% 결과는 [CORRECTED_RESULTS.md](CORRECTED_RESULTS.md)에 별도로 보관한다. 당시 전체 상태는 로컬 Git commit `8d5c5d0`, 검토용 소스는 [archive/corrected](archive/corrected)에 있다.

## 원문에서 달라지는 다섯 곳

```diff
+#include "allocation.h"
-g_table = new Entry[g_table_size]();
+g_table = new (micro_new_site(g_table_size * sizeof(Entry), 4)) Entry[g_table_size]();
-g_ballast = new uint64_t[g_ballast_elems];
+g_ballast = new (micro_new_site(g_ballast_elems * sizeof(uint64_t), 5)) uint64_t[g_ballast_elems];
-delete[] g_table;
+micro_delete_array(g_table);
-delete[] g_ballast;
+micro_delete_array(g_ballast);
```

`micro_new_site()`는 첫 할당 때 환경변수로 배치 정책을 등록하고 `arbiter_new_site()`를 호출하는 wrapper다. 4는 table, 5는 ballast의 allocation site ID다. `micro_delete_array()`는 측정 종료 후 해제 직전에 페이지 위치를 조회하고 대응하는 Arbiter deallocator를 호출한다. 두 배열 모두 trivial 원소여서 별도의 소멸자 처리는 필요 없다.

**Worker, 원문 CLI, 초기화 난수, checksum, 시간 측정은 그대로다.** `volatile` 접근, 원래 CAS, 원래 읽기 처리, **32-byte entry**, epoch **`fetch_add`**도 원문과 같다. `__atomic_load_n`이나 읽기 재시도 로직을 추가하지 않는다. 원문 337줄, 수정본 338줄이다.

`build.py`는 허용한 다섯 치환을 원문에 적용한 결과와 수정본 전체를 비교한다. 다른 수정이 있으면 빌드를 거부한다. Worker assembly도 비교해 저장한다. 이번 Clang 18.1.8 빌드에서는 주소 차이를 정규화한 **132개 명령이 동일**했다.

## 설정과 배치

| 바꿀 항목 | JSON 설정 | 실제 전달 방식 |
|---|---|---|
| Entry 개수 | `table_size` | 원문 `--table-size` |
| Worker 수 | `victims` | 원문 `--victims` |
| Ballast 크기 MiB | `ballast_mib` | 원문 `--ballast-mb` |
| 읽기 확률 인자 | `read_percent` | 원문 `--read-pct` |
| DRAM·CXL node | `local_node`, `cxl_node` | `MICRO_LOCAL_NODE`, `MICRO_CXL_NODE` |
| Table 위치 | `table_node` | `MICRO_TABLE_NODE` |
| Ballast CXL 비율 | `ballast_percent: [0, 50]` | `MICRO_BALLAST_CXL_PERCENT` |
| 비율별 구간 배치 | `stripe_pages: 512` | `MICRO_PLACEMENT_STRIPE_PAGES` |

Entry 크기와 epoch 구현은 원문의 32 B와 `fetch_add`로 고정한다. 기존 `--entry-bytes`, `--epoch-store` 빌드 옵션은 현재 경로에서 사용하지 않는다. 새 배치 CLI도 benchmark에 추가하지 않는다.

기존 `confirm.json`의 50%는 `MPOL_INTERLEAVE`로 DRAM/CXL 페이지를 번갈아 배치한다. 할당마다 확률적으로 node를 선택하는 구현이 아니다. 주 비교는 table을 CXL에 고정하고 ballast만 0% 대 50%로 바꾼다. 따라서 여기서 0%는 table까지 DRAM이라는 뜻이 아니다.

**0~100%를 10% 간격으로 한 번씩 비교하려면 `configs/sweep.json`을 사용한다.** 이 설정은 `stripe_pages: 512`로 2 MiB 구간마다 요청 비율을 나눠 배치하며, 모든 비율에 같은 정책을 적용한다. 기존 페이지 단위 interleave와 구분한 결과는 [SWEEP_RESULTS.md](SWEEP_RESULTS.md)에 있다. `retry_on_load: false`이므로 부하가 감지되어도 재실행하지 않고 표시만 한다.

## 빌드와 실행

Linux, C++17 compiler, Python 3.9+, `libnuma-dev`, `libjemalloc-dev`, `numactl`, GNU time, `objdump`, systemd user scope가 필요하다. 이 호스트에서는 CPU/DRAM/CXL node가 0/0/2다. 저장소의 LLVM 18 bundle이 있으면 사용하고, `--cxx`로 다른 compiler를 지정할 수 있다.

저장소 root에서 실행한다.

```sh
python3 experiments/microbenchmark/build.py
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/smoke.json --diagnostic
python3 experiments/microbenchmark/check_checksum.py
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/confirm.json

# 0, 10, 20, ..., 100% 각각 한 번씩 비교한다.
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/sweep.json

# 필요한 경우 별도 경계 조건도 실행한다.
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/boundaries.json
```

- `confirm.json`: 16 entries, ballast 0/50%, 30초 × 5쌍.
- `boundaries.json`: 16 entries의 0/100%, 256 entries의 0/50%, 각각 20초 × 3쌍.
- `smoke.json`: 작은 입력의 배치 확인. `--diagnostic`이면 처리량을 요약에 포함하지 않는다.
- 기본 결과 경로는 `results/YYYYMMDD-HHMMSS`, 시각은 Asia/Seoul 기준이다. `--output 새/디렉터리`로 지정할 수 있다.

한 번 직접 실행하려면 다음처럼 환경변수를 준다. 반복 측정에는 자원 제한·외부 부하 검사가 있는 `run.py`를 사용한다.

```sh
MICRO_LOCAL_NODE=0 MICRO_CXL_NODE=2 MICRO_TABLE_NODE=2 \
MICRO_BALLAST_CXL_PERCENT=50 \
numactl --cpunodebind=0 --membind=0 \
  experiments/microbenchmark/build/microbenchmark \
  --victims 32 --noise 0 --mode none --duration 30 \
  --table-size 16 --ballast-mb 8192 --read-pct 50
```

## 무엇을 확인하는가

모든 조건은 같은 binary를 사용하고 실행 순서를 round마다 뒤집는다. 처리량은 원문에 출력된 `total_ops / elapsed / 1e6`이며, 원문의 elapsed 출력 정밀도는 0.001초다. 향상률은 같은 round의 처리량 비율 변화율을 평균한다. Binary·소스 hash, 설정, 명령, 환경, 로그, 페이지 수와 CSV를 저장한다.

실제 배치는 **원문이 측정을 끝내고 thread를 join한 뒤 호출하는 해제 wrapper**에서 전체 페이지를 조회해 확인한다. `move_pages(..., nodes=nullptr)` 조회는 페이지를 이동하지 않는다. 초기화와 이 조회는 원문의 측정 시간 밖이다. `MICRO_CHECK_PAGES_AFTER=0`으로 직접 실행 시 조회를 끌 수 있으며 반복 runner는 항상 켠다.

원문에는 version 합·쓰기 횟수·epoch 일치 검사가 없다. 현재 runner의 `placement_valid`는 설정과 페이지 배치 검사 통과를 의미한다. 원문에 없던 correctness 검사를 worker에 추가하지 않는다.

`check_checksum.py`는 기존 실행 파일을 단일 worker로 실행하고, 완료 작업 수만큼 독립 순차 reference를 재생해 checksum을 비교한다. 다중 worker의 혼합 읽기·쓰기 checksum은 실행 순서에 따라 달라진다. 단일 worker 대조를 다중 worker 전체 동작의 정확성 증명으로 해석하지 않는다.

원문의 `read_thresh`는 `uint32_t`여서 `--read-pct 100`이 0으로 wrap하는 동작도 유지한다. Reference도 이를 따르며, 주 성능 실험은 `--read-pct 50`을 사용한다.

## 소스와 이전 결과

```text
original/coherence_noise.cpp    제공된 원문 337줄
baseline/coherence_noise.cpp    original과 완전히 동일
modified/coherence_noise.cpp    allocation 연결만 변경한 338줄
support/allocation.cpp          환경변수 설정, 할당·해제 wrapper
support/placement.cpp           배치 정책 등록과 전체 페이지 조회
support/runtime/                고정한 과거 jemalloc backend
build.py / run.py               빌드와 반복 측정
check_checksum.py              원문 단일 worker checksum 대조
archive/corrected/             이전 수정 루프 검토용 소스
CORRECTED_RESULTS.md            이전 수정 루프의 결과
RESULTS.md                      현재 원본 루프의 결과
```

`build/original-to-modified.diff`와 `build/baseline-to-modified.diff`에 실제 diff를 생성한다. 원문과 동봉 runtime의 hash는 `provenance.json`으로 고정했다. 자동 compiler selection은 이 실험에 포함되지 않는다.
