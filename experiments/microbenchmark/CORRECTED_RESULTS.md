> 이전 수정 루프 실험 기록입니다. 소스·스크립트 전체는 로컬 Git commit `8d5c5d0`에 보존되어 있습니다. 현재 기본 실험은 원본 루프를 사용하므로 이 수치와 구분합니다.

# Microbenchmark 배치 효과 재현 결과

2026년 12월 11일 · `experiment/microbenchmark`

**16 entries를 사용하는 조건에서 ballast의 절반을 CXL에 배치하면 처리량이 증가하는 현상을 재현했다.** 30초씩 5쌍을 측정했으며, ballast 전부 DRAM은 평균 **58.549 Mops/s**, 절반 CXL은 **69.648 Mops/s**였다. 같은 round끼리 비교한 향상률의 평균은 **+19.02%**이며 5쌍 모두 양수였다.

이전의 +15.62%와 같은 방향의 결과다. 이번 수치는 독립 디렉터리에 구성한 새 실행 파일과 현재 호스트에서 얻은 **새 측정값**이다. 과거 수치를 그대로 옮긴 것이 아니다.

## 이 결과를 만드는 설정

| 항목 | 이번 확인 실험 | 설정 위치 |
|---|---|---|
| Table 원소 수 | **16개** | `confirm.json` → `table_size` |
| 원소 하나의 크기 | **64 B**, table 전체 1 KiB | `build.py --entry-bytes 64` |
| Worker | 32개, node 0의 CPU 0–31에서 실행 | `victims`, `cpu_node` |
| 읽기와 쓰기 | 각각 약 50% | `read_percent: 50` |
| Ballast 크기 | **8 GiB** | `ballast_mib: 8192` |
| Table 위치 | **CXL node 2**, 비교 내내 고정 | `table_node: 2` |
| Ballast 위치 | node 0 DRAM 100% 대 node 0/2 절반씩 | `ballast_percent: [0, 50]` |
| Epoch 갱신 | worker별 atomic store | `build.py --epoch-store 1` |
| 별도 noise thread | 없음 | runner가 `--noise 0 --mode none` 지정 |
| 측정 | 조건마다 30초 × 5회, round별 실행 순서 반전 | `seconds: 30`, `rounds: 5` |

**Ballast 0%는 table까지 DRAM에 둔다는 뜻이 아니다.** 두 조건 모두 table은 CXL에 있으며 ballast 위치만 바뀐다. “Entry 수를 줄여 +19.02%”라는 비교도 아니다. Entry 수를 16으로 고정한 두 배치의 차이다.

사용자가 기억한 “+α” 중 이 확인 실험에 들어 있는 코드 설정은 **64 B entry와 epoch store**다. 이는 두 배치에 공통으로 적용한다. 그 효과와 ballast 배치 효과를 합산해 향상률을 만들지 않는다.

## 다섯 번의 확인 결과

| Round | Ballast DRAM 100% | Ballast CXL 50% | 쌍별 변화 |
|---|---:|---:|---:|
| 1 | 56.474 | 70.732 | +25.25% |
| 2 | 59.618 | 70.270 | +17.87% |
| 3 | 58.583 | 68.245 | +16.49% |
| 4 | 58.677 | 70.563 | +20.26% |
| 5 | 59.390 | 68.432 | +15.22% |
| 평균 | **58.549** | **69.648** | **+19.02%** |

처리량 단위는 Mops/s다. 1 op는 table 읽기 또는 쓰기, ballast 읽기, epoch 갱신을 완료한 작업 하나다.

계산은 `ops / elapsed_seconds / 1e6`이며, 변화율은 각 round의 `(CXL 50% / DRAM 100% − 1) × 100`을 평균한다. 두 평균 처리량의 비율을 취하는 계산과는 약간 다르다. 5개의 paired 변화율을 재표집한 percentile bootstrap 95% 구간은 **+16.26%–+22.29%**다. 모든 5⁵개 조합을 계산했다. 같은 호스트에서 얻은 작은 반복 표본이므로 다른 머신이나 입력까지 보장하는 구간은 아니다.

근거: [실행별 CSV](results/20261211-confirm/runs.csv), [요약 JSON](results/20261211-confirm/summary.json), [실행 환경과 빌드 기록](results/20261211-confirm/manifest.json).

## 어떤 조건에서는 효과가 사라지는가

별도 비교로 ballast를 전부 CXL에 두는 경우와 table을 256 entries로 늘리는 경우를 측정했다. 각 비교에 자체 DRAM-ballast 기준 실행을 포함했으며, 확인 실험과 합치지 않았다.

| Table 크기 | 비교하는 ballast 배치 | DRAM 기준 평균 | 비교 배치 평균 | 쌍별 평균 변화 | 반복 |
|---|---|---:|---:|---:|---|
| **16 entries** | **CXL 50%** | **58.549** | **69.648** | **+19.02%** | 30초 × 5쌍, 5쌍 모두 증가 |
| 16 entries | CXL 100% | 58.408 | 40.283 | **−30.99%** | 20초 × 3쌍, 3쌍 모두 감소 |
| 256 entries | CXL 50% | 532.162 | 127.404 | **−76.06%** | 20초 × 3쌍, 3쌍 모두 감소 |

처리량 단위는 Mops/s다. Table은 세 비교 모두 CXL에 두었다. 256 entries는 64 B × 256 = 16 KiB다.

따라서 이 입력에서 이득을 재현하는 조합은 **작은 16-entry table + ballast 절반 CXL + 앞서 고정한 나머지 설정**이다. Ballast를 많이 CXL에 둘수록 좋아지지는 않는다. Entry를 줄이는 것도 절대 처리량을 높이는 최적화로 읽으면 안 된다. 작은 table이 더 강한 경합을 만들고, 그 조건에서 ballast 배치 효과의 방향이 달라진다는 결과다. 16과 256 사이의 전환점이나 최적 비율 전체를 탐색한 실험은 아니다.

근거: [경계 조건 설정](configs/boundaries.json), [실행별 CSV](results/20261211-boundaries/runs.csv), [요약 JSON](results/20261211-boundaries/summary.json), [환경 기록](results/20261211-boundaries/manifest.json).

## 실제로 절반이 CXL에 있었는가

성능을 측정하는 **모든 실행에서 타이머를 멈춘 다음 객체의 전체 페이지를 조회**했다. 조회는 `move_pages`에 `nodes=nullptr`를 전달하며 페이지를 이동하지 않는다. 초기화와 페이지 조회 시간은 위 처리량에서 제외된다.

| 객체와 배치 | 조회한 페이지 | 그중 CXL 페이지 |
|---|---:|---:|
| 16-entry table, 두 조건 공통 | 1 | 1 |
| Ballast DRAM 100% | 2,097,153 | **0** |
| Ballast CXL 50% | 2,097,153 | **1,048,576** |
| Ballast CXL 100%, 별도 비교 | 2,097,153 | **2,097,153** |

8 GiB는 정확히 2,097,152개의 4 KiB 크기와 같지만, 배열 시작점이 페이지 경계와 일치하지 않아 객체가 겹치는 페이지는 하나 더 많다. 50% 배치는 `MPOL_INTERLEAVE`를 이용해 DRAM/CXL 페이지를 번갈아 둔다. **할당할 때마다 50% 확률로 node를 고르는 코드가 아니다.**

할당기 로그의 `target_assigned_bytes=5,369,757,696`은 jemalloc의 여유 extent 등을 포함한 backing budget 계산값이다. 이를 “8 GiB payload 중 약 5 GiB가 CXL”이라고 해석하면 안 된다. 객체의 실제 배치 판단에는 위 전체 페이지 조회를 사용한다.

작은 32 MiB 진단에서는 0/50/100% 각각에 대해 측정 전후 페이지 수와 node 순서 hash도 일치했다. 이 진단의 처리량은 성능 요약에 포함하지 않았다. [진단 원자료](results/20261211-smoke/runs.csv)

총 **22회 성능 실행**에서 correctness 검사와 전체 페이지 배치 검사가 통과했다. 실행 파일 hash는 모두 같았으며 swap과 감지된 외부 CPU 부하로 기각한 시도는 없었다. 별도로 읽기 0%·100% 입력과 잘못된 비율·worker 수·node 조합의 거부 동작도 확인했다. [추가 검사 기록](results/20261211-checks/semantic-checks.json), [전체 로그와 통계 대조 결과](results/20261211-checks/final-audit.json)

## Checksum은 정답과 일치하는가

**추가한 단일 worker 진단 15개에서 실제 checksum과 독립적으로 계산한 예상 checksum이 모두 일치했다.** 기존 성능 실행 파일을 재빌드하지 않고 그대로 실행했다. 이 진단은 성능 비교와 별도로 진행했으며 +19.02% 계산에 포함하지 않는다.

| Table | Ballast | 읽기 비율 | CXL 배치 | 정답 대조 |
|---|---|---|---|---|
| 16 entries | 32 MiB | 0%, 50%, 100% | 각각 0%, 50%, 100% | **9/9 통과** |
| 256 entries | 32 MiB | 50% | 0%, 50%, 100% | **3/3 통과** |
| 16 entries | 8 GiB | 50% | 0%, 50%, 100% | **3/3 통과** |

별도 [순차 reference](archive/corrected/serial_reference.cpp)는 benchmark 함수를 호출하지 않는다. 자체 배열을 만들고 초기 seed부터 데이터를 재생성한 뒤, 실제 실행이 완료한 작업 수만큼 단일 worker의 읽기·쓰기를 순서대로 계산한다. 그 결과의 checksum과 쓰기 횟수를 실제 실행의 출력과 비교했다. 예를 들어 8 GiB·50% CXL 진단은 실제와 예상 checksum이 모두 `0x7c5e433fc7622ff4`였다. [15개 대조 결과](results/20261211-checksum/checks.csv), [검증 요약](results/20261211-checksum/summary.json)

기존 성능 실행의 `checksum`은 **각 worker가 읽은 table 값과 ballast 값을 더한 64-bit 합을, worker 사이에서 XOR한 값**이다. 덧셈의 overflow는 unsigned 정수의 modulo 2⁶⁴ 연산이다. 두 실행의 완료 작업 수가 다르면 checksum도 달라지며, 32개 worker가 동시에 쓰는 경우에는 같은 작업 수라도 읽힌 table 값이 실행 순서에 따라 달라질 수 있다. 따라서 DRAM과 CXL 실행의 checksum이 서로 같은지를 검사하는 것은 올바른 기준이 아니다.

기존 `validation: status=ok`는 **남은 lock이 없는지, version 합이 쓰기 횟수와 같은지, worker별 epoch가 완료 작업 수와 같은지**를 검사한 결과다. 예상 checksum과 비교한 결과는 아니다. 특히 `reads`는 `ops − writes`로 출력하므로 `reads + writes = ops` 자체는 독립적인 정확성 증거가 아니다.

이번 재검사에서도 기존 22개 로그의 불변식·배치 검사가 통과했고, 원자료에서 다시 계산한 향상률은 동일했다. 다만 과거 32-worker 혼합 실행은 각 읽기의 실행 순서를 기록하지 않았으므로 그 checksum의 정답을 사후에 재생할 수 없다. **확인된 결론은 기존 불변식 검사와 추가 15개 단일 worker 정답 대조에서 오류가 없다는 것**이다. 모든 동시 실행 순서의 정확성을 증명한 것은 아니다. [기존 로그의 재검사 기록](results/20261211-checksum/archived-invariants.json)

재실행 명령은 `python3 experiments/microbenchmark/check_checksum.py`다. 실제 executable의 hash, reference 소스·실행 파일의 hash, 각 실행 명령과 원본 로그를 별도 결과 디렉터리에 보관한다.

## 코드와 script에서 달라진 부분

| 파일 | 역할 |
|---|---|
| [original/coherence_noise.cpp](original/coherence_noise.cpp) | 제공된 **337줄 원문**을 그대로 보관 |
| [archive/corrected/baseline.cpp](archive/corrected/baseline.cpp) | 기존 동기화·layout·epoch 수정을 포함한 **433줄 기준 코드** |
| [archive/corrected/modified.cpp](archive/corrected/modified.cpp) | 기준 코드에 배치 CLI와 명시적 allocation을 더한 **466줄 수정본** |
| [support/placement.cpp](support/placement.cpp) | node·비율 설정, 전체 페이지 위치 조회 |
| [support/runtime](support/runtime) | 과거 실험의 jemalloc 배치 runtime 사본 |
| [build.py](archive/corrected/build.py) | 독립 빌드, 원문 hash 확인, diff·worker assembly 비교 |
| [run.py](archive/corrected/run.py) | config 기반 반복 실행, 로그 검증, paired 통계와 원자료 저장 |

수정본의 table은 `arbiter_new_site(..., 64, 4, 0)`, ballast는 `arbiter_new_site(..., 64, 5, 0)`으로 할당한다. Site 4/5는 두 객체를 구별하는 고정 번호다. 초기화 전에 `arbiter_set_site_placement(5, local_node, percent, cap)`으로 ballast 정책을 정한다. 이는 당시 compiler가 삽입하던 호출을 소스에 명시한 것이다.

`victim_thread()`의 소스는 기준 코드와 동일하다. 이번 Clang 18 빌드에서 주소 차이를 정규화한 assembly도 **149개 명령, 동일한 hash**였다. 따라서 새로운 배치 CLI나 검증 코드가 worker의 매 작업에 추가되는 구조는 아니다. 원문에는 동기화 문제가 있어 원문 실행 파일의 처리량을 성능 기준으로 삼지 않는다. 위 0%와 50%는 **동일한 수정본 실행 파일**을 사용한다.

원문·runtime의 출처와 hash는 [provenance.json](provenance.json), 빌드 명령과 worker 비교는 [보존된 build manifest](results/20261211-checks/build.json)에 있다. 소스와 runtime을 모두 복사해 두었으므로 이후 실행은 예전 `~/microbench`나 과거 branch의 build 파일을 읽지 않는다. 컴파일러와 시스템 라이브러리는 필요하다.

## 결과의 의미와 재현 범위

작은 공유 table에서는 여러 worker가 같은 entry에 접근하기 쉬워진다. Ballast 접근이 느려지면 table로 돌아오는 시점도 달라지므로 경합 비용이 줄 여지가 있다. **이 설명은 관측과 양립하는 가설**이다. 이번 실행은 처리량과 배치를 측정했으며 HITM, lock 재시도 수, stall cycle을 측정하지 않았으므로 어느 비용이 얼마나 줄었는지는 확정하지 않는다.

이 실험은 사용자가 지정한 table·ballast의 배치 효과를 재현한다. 자동으로 companion을 찾아 선택하는 compiler 정책은 실행하지 않는다. 또한 과거와 worker 의미 및 배치 backend를 맞췄지만 전체 binary가 동일한 것은 아니다.

호스트는 Xeon Gold 6548Y+, Linux 6.6.92+, Clang 18.1.8, jemalloc 5.2.1이며, 이번에는 CPU 0–63이 online인 2-socket 구성에서 **node 0의 32 CPU로 실행을 제한**했다. 과거 기록은 CPU 0–31만 online이었다. 이번 설정은 THP `madvise`, governor `schedutil`이며 전역 시스템 설정은 바꾸지 않았다. 따라서 과거의 +15.62%와 이번의 +19.02%를 같은 숫자로 취급하지 않는다. [환경 기록](results/20261211-confirm/manifest.json), [라이브러리 버전과 hash](results/20261211-checks/libraries.json)

## 다시 실행하는 방법

저장소 root에서 다음 순서로 실행한다. 다른 NUMA 구성에서는 config의 node 번호부터 맞춘다.

```sh
python3 experiments/microbenchmark/build.py
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/confirm.json
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/boundaries.json
```

Entry 개수는 `table_size`, ballast CXL 비율은 `ballast_percent`를 바꾸면 된다. **이번 구현 이후에는 둘 다 config 변경만으로 재실험할 수 있다.** Entry의 byte 크기와 epoch 구현을 바꾸는 경우에만 재빌드한다. 전체 옵션과 작은 입력 진단 명령은 [README](README.md)에 있다.
