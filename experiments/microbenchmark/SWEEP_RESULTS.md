# CXL 비율 0부터 100퍼센트까지 단일 실행 비교

2026년 12월 11일 · 원본 worker, allocation만 변경

## 측정 결과

**각 비율을 30초씩 정확히 한 번 실행했다. 이번 값에서는 40%가 75.015 Mops/s로 가장 높았으며 0% 대비 +1.32%였다. 0~70%는 대체로 비슷하고 80%부터 큰 하락이 관측됐다.**

| 요청 CXL 비율 | 실제 CXL 비율 | 처리량 Mops/s | 이번 0% 대비 |
|---:|---:|---:|---:|
| 0% | 0.0000% | 74.034 | +0.00% |
| 10% | 10.0000% | 74.606 | +0.77% |
| 20% | 20.0000% | 75.001 | +1.31% |
| 30% | 30.0000% | 74.297 | +0.35% |
| 40% | 40.0000% | 75.015 | +1.32% |
| 50% | 50.0000% | 74.600 | +0.76% |
| 60% | 60.0000% | 73.594 | -0.59% |
| 70% | 70.0000% | 74.072 | +0.05% |
| 80% | 80.0000% | 39.608 | -46.50% |
| 90% | 90.0000% | 36.714 | -50.41% |
| 100% | 100.0000% | 34.523 | -53.37% |

![CXL 비율별 단일 실행 처리량과 0% 대비 변화](results/20261211-original-sweep/sweep.png)

전체 11회에서 감지된 외부 CPU 부하는 없었고 재실행도 없었다. 측정 뒤 ballast 약 209만 페이지를 모두 조회했으며, 실제 비율은 요청 비율과 **한 페이지 이내**로 일치했다. 0% 기준도 이번 sweep에서 새로 측정한 단 한 번의 값이다.

40%와 20%의 차이는 약 0.014 Mops/s로 작다. 이 한 번의 탐색으로 40%를 최적값이라고 확정하지 않는다. 80%의 급락 원인을 분리하는 hardware counter 측정은 이번 실행에 포함하지 않았다.

[원자료 CSV](results/20261211-original-sweep/runs.csv), [비율별 차이 CSV](results/20261211-original-sweep/summary.csv), [검증 기록](results/20261211-original-sweep/audit.json), [그림 SVG](results/20261211-original-sweep/sweep.svg)

## 측정 조건

| 항목 | 설정 |
|---|---|
| Ballast CXL 비율 | 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100% |
| 실행 횟수 | **각 1회**, 자동 재실행 없음 |
| 측정 시간 | 각 30초 |
| Table | 16 entries × 원문 32 B, CXL node 2 고정 |
| Worker | 32개, CPU node 0 |
| Ballast | 8 GiB, DRAM node 0 / CXL node 2 |
| 읽기 인자 | 50%, noise 없음 |
| Epoch | 원문 `fetch_add` |
| 실행 순서 | 0%부터 100%까지 순서대로 |

원본 `volatile` 접근, CAS, 읽기 처리, checksum과 시간 측정을 그대로 사용한다. 원본과 수정본의 차이는 기존과 동일한 allocation 연결 다섯 곳뿐이며 worker의 주소 차이를 정규화한 어셈블리 **132개 명령이 동일**하다.

## 중간 비율을 배치하는 방법

이번 sweep에서는 **모든 비율에 동일한 weighted stripe 정책**을 사용한다. Allocator가 backing 영역을 마련할 때 512개 페이지(이 호스트에서는 2 MiB)를 한 구간으로 삼아, 해당 구간의 앞부분을 요청 비율만큼 CXL에, 나머지를 DRAM에 배치한다. 누적 페이지 수를 기준으로 반올림 오차를 분산해 구간마다 잘린 페이지 수가 누적되지 않게 한다. `mbind`는 user data의 첫 접근 전에 적용하며 페이지 migration은 하지 않는다.

예를 들어 20%면 각 구간의 약 20% 페이지가 CXL에 놓인다. Worker의 무작위 ballast 주소 선택은 바뀌지 않는다. 실제 비율은 측정 종료 후 객체 전체 페이지를 조회해 기록한다. 객체와 allocator extent의 경계 차이 때문에 요청 비율과 아주 작은 차이가 날 수 있다.

**이전 50% 비교는 4 KiB 페이지 단위 `MPOL_INTERLEAVE`였고, 이번에는 구간 분할 정책이다.** 이번 표의 0%와 각 비율을 직접 비교하며, 이전 표의 숫자를 섞어 기준으로 삼지 않는다. 기존 0/50/100 interleave 모드는 `stripe_pages: 0`으로 보존했다.

## 결과를 읽는 방법

차이는 `각 비율 처리량 / 이번 0% 처리량 − 1`이다. 0%도 한 번만 실행하며 모든 행의 공통 기준으로 사용한다. 한 번씩만 측정했으므로 반복 평균·신뢰구간·최적 비율 확정으로 해석하지 않는다. 실행 중 외부 CPU 부하가 감지되면 CSV의 `host_contaminated`로 표시하며 다시 실행하지 않는다.

이 검사는 비율별 처리량을 탐색한다. 원본에 없는 동기화 correctness 검사를 worker에 추가하지 않는다. 페이지 배치 검증과 원문 동일성 검증을 포함한다.

## 재실행과 근거

```sh
python3 experiments/microbenchmark/build.py
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/sweep.json
```

[실험 설정](configs/sweep.json), [빌드·worker 동일성 기록](results/20261211-sweep-checks/build.json), [128 MiB allocation 사전 검사](results/20261211-sweep-checks/allocation-checks.json), [실행 환경](results/20261211-original-sweep/manifest.json)

사전 검사는 worker를 실행하지 않고 10/50/90%의 allocation과 실제 페이지 위치만 확인했다. 각 비율의 30초 성능 측정에는 포함하지 않는다.
