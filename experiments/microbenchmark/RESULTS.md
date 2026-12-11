# 원본 루프에서 allocation만 변경한 재현 결과

2026년 12월 11일 · `experiment/microbenchmark`

후속 [0~100%를 10% 간격으로 각 1회 비교한 결과](SWEEP_RESULTS.md)는 별도 문서에 있다. 이 문서는 앞선 0%/50% interleave 5쌍 비교 기록이다.

**원본 worker를 그대로 사용하는 allocation-only 버전이다.** 이전에 사용한 동기화 수정 루프는 [별도 결과 문서](CORRECTED_RESULTS.md)와 `archive/corrected/`에 보관했다. 이전 +19.02%를 현재 원본 버전의 측정값으로 사용하지 않는다.

## 원본 루프의 측정 결과

**Ballast 50% CXL은 0% 대비 쌍별 평균 −1.92%였다. 원본 그대로의 이번 설정에서는 이전 수정 루프의 성능 향상을 재현하지 못했다.**

| Round | Ballast DRAM 100% | Ballast CXL 50% | 쌍별 변화 |
|---|---:|---:|---:|
| 1 | 74.195 | 74.223 | +0.04% |
| 2 | 76.175 | 73.635 | -3.33% |
| 3 | 76.172 | 74.597 | -2.07% |
| 4 | 76.174 | 74.229 | -2.55% |
| 5 | 76.039 | 74.758 | -1.68% |
| 평균 | **75.751** | **74.288** | **-1.92%** |

처리량 단위는 Mops/s다. 5쌍 중 1쌍만 +0.04%였고 나머지는 감소했다. Paired percentile bootstrap 95% 구간은 **−2.83%–−0.83%**다. 5⁵개 재표집 조합을 전부 계산했으며, 이 작은 표본과 현재 호스트에 대한 구간이다.

채택한 성능 실행은 **10회**다. Round 4의 DRAM-ballast 첫 시도는 외부 CPU 부하가 감지되어 제외하고 다시 실행했다. 제외한 시도도 원본 로그와 host 기록을 남겼다. 채택한 실행은 모두 실제 페이지 배치 검사에 통과했고 swap은 없었다.

Table 16 entries는 512 B이며 모두 CXL에 있었다. Ballast가 겹치는 2,097,153개 페이지 중 CXL 페이지는 0% 설정에서 **0개**, 50% 설정에서 **1,048,576개**였다. 측정 뒤 해제 전에 전체 페이지를 조회했다.

이전 +19.02%와 이번 −1.92% 사이에는 entry 크기, epoch 연산, 잠금 및 읽기 처리 등 여러 차이가 있다. 이 비교만으로 차이를 `__atomic_load_n` 하나의 효과로 해석하지 않는다. 현재 결과는 요청한 원문을 고정한 상태에서의 allocation 정책 효과다.

[원자료 CSV](results/20261211-original-confirm/runs.csv), [요약](results/20261211-original-confirm/summary.json), [환경과 명령 기록](results/20261211-original-confirm/manifest.json), [원문 동일성 및 빌드 기록](results/20261211-original-checks/build.json), [실제 diff](results/20261211-original-checks/original-to-modified.diff), [최종 대조 결과](results/20261211-original-checks/final-audit.json)

## 원문과의 차이

`original/coherence_noise.cpp`와 `baseline/coherence_noise.cpp`는 byte 단위로 동일하다. `modified/coherence_noise.cpp`는 다음 다섯 곳만 다르다.

| 위치 | 변경 |
|---|---|
| Include | `allocation.h` 한 줄 추가 |
| Table allocation | `new[]` → `micro_new_site()`가 제공한 공간에 placement new |
| Ballast allocation | 같은 방식으로 allocation 교체 |
| Table deallocation | `delete[]` → 대응하는 `micro_delete_array()` |
| Ballast deallocation | 같은 방식으로 deallocation 교체 |

원문 **337줄**, 수정본 **338줄**이다. Build script가 원문에 이 다섯 치환만 적용한 결과와 수정본 전체를 대조하며, 다른 변경이 있으면 실패한다. 원본과 수정본의 worker 소스가 같고, 이번 Clang 18.1.8 빌드에서는 주소 차이를 정규화한 **132개 어셈블리 명령도 동일**했다.

`micro_new_site()`는 환경변수에서 정책을 읽고 `arbiter_new_site()`를 호출한다. Site 4가 table, 5가 ballast다. `micro_delete_array()`는 원래 측정과 thread join이 끝난 뒤 실제 페이지 위치를 조회하고 `arbiter_cxx_delete_array_maybe()`로 해제한다. Worker에 배치 검사나 별도 동기화 코드를 넣지 않는다.

[원문](original/coherence_noise.cpp), [수정본](modified/coherence_noise.cpp), [할당 wrapper](support/allocation.cpp), [빌드 검사](build.py)

## 실행 조건

| 항목 | 원본 버전 |
|---|---|
| Entry 크기 | **32 B**, 원문 그대로 |
| Epoch | **atomic fetch_add**, 원문 그대로 |
| Table 접근 | 원문의 `volatile`, CAS, 읽기 처리 그대로 |
| Worker | 32개, node 0의 CPU에서 실행 |
| Table 위치 | CXL node 2 고정 |
| Ballast | 8 GiB, node 0 DRAM 또는 node 0/2 분할 배치 |
| 읽기 인자 | `--read-pct 50` |
| Noise | 없음 |
| 주 비교 | 16 entries, ballast 0% 대 50%, 각 30초 × 5쌍 |

각 쌍은 동일한 실행 파일로 실행하며 round마다 순서를 반전한다. 처리량은 원문에 출력된 작업 수를 원문 elapsed로 나눈다. Elapsed 출력은 원래대로 소수점 세 자리이므로 그 정밀도를 그대로 사용한다. 향상률은 `(같은 round의 비교 배치 처리량 / DRAM ballast 처리량 − 1) × 100`의 평균이다.

## 원문 유지와 checksum 확인

작은 입력으로 ballast CXL 0/50/100%의 실제 배치를 확인했다. 각각 CXL 페이지가 0/8,193, 4,096/8,193, 8,193/8,193으로 관측됐다. [배치 진단 CSV](results/20261211-original-smoke/runs.csv)

**기존 실행 파일을 사용한 단일 worker checksum 대조 15개가 모두 일치했다.** 16/256 entries, ballast 32 MiB/8 GiB, CXL 0/50/100%를 포함한다. 독립 순차 reference가 같은 초기 seed에서 데이터를 생성하고 실제 완료 작업 수만큼 계산한다. [검증 CSV](results/20261211-original-checksum/checks.csv), [검증 요약](results/20261211-original-checksum/summary.json)

원문 `read_thresh`가 `uint32_t`인 것도 유지했다. 따라서 `--read-pct 100`에서 threshold가 0으로 wrap하는 원문 동작을 reference도 그대로 따른다. 이 진단을 읽기 전용 테스트라고 부르지 않는다. 주 성능 비교는 `--read-pct 50`이다.

원문에는 version 합·쓰기 횟수·epoch 일치 검사가 없다. 현재 CSV의 `placement_valid`는 설정과 실제 페이지 배치가 맞다는 뜻이며, 다중 worker의 correctness 검사를 통과했다는 뜻은 아니다. 원문의 동기화 동작을 수정하지 않았으므로 이번 결과는 **그 원문 workload의 처리량과 메모리 배치 비교**로 해석한다. 단일 worker checksum 대조도 모든 다중 worker 실행 순서를 검증하지는 않는다.

## 재실행

```sh
python3 experiments/microbenchmark/build.py
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/confirm.json
```

Entry 개수와 ballast 비율은 JSON에서 바꾼다. Runner는 원문 CLI에 없는 배치 설정을 `MICRO_*` 환경변수로 전달한다. `boundaries.json`도 원본 실행 파일과 호환되게 바꿨으며, 필요하면 별도로 실행할 수 있다. 이번 원본 성능 재측정은 위 확인 실험 5쌍이다. 전체 설정·검증 명령은 [README](README.md)에 있다.
