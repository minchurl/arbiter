# original — 원본 루프로 진행한 이번 실험

[코드: original.cpp](original.cpp) · [실측 원자료: original.json](results/original.json) · [이전 modified 실험](modified.md)

`original.cpp`는 제공된 원본에서 **table/ballast의 할당·해제만 연결한 버전**이다.
워커의 `volatile` 접근, `__sync` CAS, 32-byte entry, epoch `fetch_add`는 그대로다.
`build.py`가 할당 관련 변경 다섯 곳을 되돌렸을 때 제공된 원본과 일치하는지 확인한다.

## 이번 결과: CXL 비율 0~100%, 조건당 1회

2026-12-11 측정. **40%에서 관측값이 가장 높았지만(+1.32%), 조건당 1회이므로 최적 비율로 확정할 수 없다.**
0~70%는 0% 대비 −0.59~+1.32% 범위였고, 80%부터 처리량이 크게 감소했다.

| Ballast의 CXL 비율 | 처리량 (Mops/s) | 0% 대비 |
|---:|---:|---:|
| 0% | 74.034 | 기준 |
| 10% | 74.606 | +0.77% |
| 20% | 75.001 | +1.31% |
| 30% | 74.297 | +0.35% |
| 40% | 75.015 | +1.32% |
| 50% | 74.600 | +0.76% |
| 60% | 73.594 | −0.59% |
| 70% | 74.072 | +0.05% |
| 80% | 39.608 | −46.50% |
| 90% | 36.714 | −50.41% |
| 100% | 34.523 | −53.37% |

공통 설정은 **32 workers, 16 entries, ballast 8 GiB, read 50%, noise 없음, 조건당 30초**다.
CPU와 일반 메모리는 node 0, CXL은 node 2이며 **table은 항상 CXL**에 둔다.
비율은 table이 아닌 ballast에 적용한다. 0→100% 순서로 총 11회 측정했고 재시도는 없었다.

각 2 MiB 배치 구간(4 KiB 페이지 512개)에 지정한 비율만큼 CXL 페이지를 배정한다.
이는 난수를 뽑아 배열 전체를 확률적으로 CXL에 놓는 방식이 아니라 **한 ballast 배열 내부의 페이지 비율을 조절하는 방식**이다.
메모리를 처음 접근하기 전에 배치를 지정하고, 측정 후 전체 페이지의 실제 위치를 조회했다.
실제 비율은 각 조건에서 목표의 1페이지 이내였고, 기록된 동시 CPU 부하와 swap은 없었다.

처리량은 `total_ops / elapsed / 1e6`, 변화율은 `(해당 처리량 / 0% 처리량 − 1) × 100`이다.
원본의 elapsed 출력 정밀도(소수점 3자리)를 그대로 사용한다.

## 같은 원본 루프로 먼저 측정한 0% / 50%

| 배치 방식 | 0% 평균 | 50% 평균 | 라운드별 변화율 평균 | 횟수 |
|---|---:|---:|---:|---:|
| 4 KiB 페이지 교대 배치 (`MPOL_INTERLEAVE`) | 75.751 | 74.288 | −1.92% | 각 5회 |

단위는 Mops/s. 나머지 설정은 위와 같지만 배치 방식이 다르므로 이번 2 MiB 구간 실험과 합산하지 않는다.
이 기록에는 부하로 제외된 시도 1개도 원자료에 보존했다(채택 10회, 총 시도 11회).
이전의 **+19.02%는 [modified](modified.md)의 결과**이며 이 원본 루프의 결과가 아니다.

## 실행

저장소 루트에서 실행한다. C++17 컴파일러(측정에는 Clang 18), jemalloc·libnuma 개발 라이브러리,
`numactl`, `objdump`, 사용자 systemd가 필요하며 기본 CXL 노드는 2다.

```sh
python3 experiments/microbenchmark/build.py
python3 experiments/microbenchmark/run.py original
```

기본값이 위의 0~100% 실험이며 **조건당 1회, 자동 재시도 없음**이다.
entry 개수와 측정 비율은 소스 변경 없이 지정한다.

```sh
python3 experiments/microbenchmark/run.py original --entries 256 --percent 0 50
```

이전의 페이지 교대 배치를 쓰려면 `--stripe-pages 0 --percent 0 50`을 추가한다.
`--dry-run`은 실행할 설정만 출력한다. 새 결과는 `build/runs/`에 실행당 JSON 한 개로 저장한다.
기존 실측 결과는 `results/original.json`의 `sweep`, `interleave`로 구분했으며,
설정·집계·각 실행의 명령·로그·호스트 상태를 함께 담았다.

## 남긴 파일

| 파일 | 역할 |
|---|---|
| `original.cpp`, `modified.cpp` | 비교할 두 워커 소스 |
| `original.md`, `modified.md` | 버전별 설정과 결과 |
| `build.py`, `run.py` | 공용 빌드·실행 스크립트 |
| `support/` | 할당·배치 및 두 소스에 필요한 공용 런타임 |
| `results/original.json`, `results/modified.json` | 버전별 실측 원자료 |

중복 baseline, archive, 별도 config, checksum 검사와 임시 진단 파일은 제거했다.
정리 전 파일은 원자료의 `archive_commit`에 기록된 Git 커밋에서 복원할 수 있다.
