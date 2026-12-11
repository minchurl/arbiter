# original — 순수 원본과 CXL 배치 버전

## 비교할 코드는 이 네 파일

| 파일 | 내용 | CXL 비율 조절 |
|---|---|---|
| [original.cpp](original.cpp) | 제공된 원본 그대로. 일반 `new[]` / `delete[]` | 없음 |
| [original_cxl.cpp](original_cxl.cpp) | original에서 table/ballast의 할당·해제만 변경 | 있음 |
| [modified.cpp](modified.cpp) | atomic/retry, 잠금 처리, entry 크기, epoch 등을 수정한 버전. 일반 `new[]` / `delete[]` | 없음 |
| [modified_cxl.cpp](modified_cxl.cpp) | modified에 CXL 할당·배치 설정 추가 | 있음 |

`original.cpp`는 제공된 337줄 원본과 바이트 단위로 동일하다.
`original_cxl.cpp`는 헤더 추가와 두 배열의 할당·해제, 총 다섯 곳만 다르다.
두 파일의 `volatile` 접근, `__sync` CAS, 32-byte entry, epoch `fetch_add`는 같다.
`build.py`가 이 관계와 각 쌍의 워커 소스 일치를 확인한다.
[modified 변경 내역](modified.md)에서 전체 수정과 CXL 추가를 따로 설명한다.

CXL 배치와 측정 보조 구현은 [support.h](support.h) 한 개로 합쳤다.
이 파일의 앞부분은 함수 선언·선택적 측정 도우미이고, 뒷부분은 기존 jemalloc/NUMA 배치 구현이다.
기존 10개 support 파일을 합쳤으며, 빌드 시 구현별 번역 단위와 최적화 옵션을 유지한다.
순수 original은 이 헤더도 사용하지 않는다. 순수 modified는 측정 도우미만 사용하고 CXL 할당 구현을 링크하지 않는다.

**아래 기존 결과의 original / modified는 각각 `original_cxl` / `modified_cxl`을 뜻한다.**
순수 버전끼리 비교한 결과가 아니다. 특히 비율 0%도 **table은 CXL, ballast만 local**이다.
순수 버전은 runner가 지정한 일반 메모리 정책을 따르며, 기본 실행에서는 table과 ballast 모두 local이다.

## 0~100% 나란히 비교: 각 버전·조건당 1회

2026-12-11 같은 호스트에서 측정했다. original은 기존 기록(13:19 시작), modified는 추가 측정(13:52 시작)을 사용했다.
**original은 40%에서 +1.32%, modified는 50%에서 +19.35%로 각자의 0% 대비 가장 높게 관측됐다.**
절대 처리량은 0~70%에서 original이 높았고, 80~100%에서는 modified가 높았다.

| Ballast CXL | original_cxl (Mops/s) | 자체 0% 대비 | modified_cxl (Mops/s) | 자체 0% 대비 | modified_cxl / original_cxl 변화 |
|---:|---:|---:|---:|---:|---:|
| 0% | 74.034 | 기준 | 56.122 | 기준 | -24.19% |
| 10% | 74.606 | +0.77% | 60.311 | +7.46% | -19.16% |
| 20% | 75.001 | +1.31% | 60.932 | +8.57% | -18.76% |
| 30% | 74.297 | +0.35% | 62.877 | +12.04% | -15.37% |
| 40% | 75.015 | +1.32% | 64.791 | +15.45% | -13.63% |
| 50% | 74.600 | +0.76% | 66.982 | +19.35% | -10.21% |
| 60% | 73.594 | -0.59% | 64.727 | +15.33% | -12.05% |
| 70% | 74.072 | +0.05% | 57.126 | +1.79% | -22.88% |
| 80% | 39.608 | -46.50% | 50.109 | -10.71% | +26.51% |
| 90% | 36.714 | -50.41% | 44.140 | -21.35% | +20.23% |
| 100% | 34.523 | -53.37% | 39.982 | -28.76% | +15.81% |

`0% 대비`는 **각 버전 자신의 0%**를 기준으로 계산한다.
마지막 열은 같은 CXL 비율에서 `(modified / original − 1) × 100`이다.
예를 들어 50%에서 modified는 자체 기준으로 +19.35% 개선됐지만, original보다 처리량이 10.21% 낮다.
80%에서는 modified가 original보다 26.51% 높다.

공통 설정은 **32 workers, 16 entries, ballast 8 GiB, read 50%, noise 없음, 조건당 30초**다.
CPU와 일반 메모리는 node 0, CXL은 node 2이며 **table은 항상 CXL**에 둔다.
Clang 18.1.8, 워커 `-O2 -march=native`, 공용 배치 런타임도 같다.
entry 크기와 워커 동작은 각 버전을 유지했다: original은 32 B·epoch fetch_add,
modified는 64 B·epoch store 및 atomic/retry 경로다. [코드 변경 내역](modified.md#original과-다른-점)을 참고한다.

비율은 table이 아닌 ballast에 적용한다. **각 버전에서 0→100% 순서로 총 11회**, 재시도 없이 측정했다.
original을 추가로 재실행하지 않았다. 두 실험은 측정 시각이 다르고 조건당 1회이므로,
차이를 반복 측정 평균이나 확정된 최적 비율로 해석하지 않는다.

두 버전 모두 각 2 MiB 배치 구간(4 KiB 페이지 512개)에 지정 비율의 CXL 페이지를 배정했다.
이는 난수를 뽑아 배열 전체를 확률적으로 CXL에 놓는 방식이 아니라 **한 ballast 배열 내부의 페이지 비율을 조절하는 방식**이다.
처음 접근하기 전에 배치를 지정하고 측정 후 전체 페이지의 실제 위치를 조회했다.
두 실험 모두 실제 비율은 목표의 1페이지 이내였고, 기록된 동시 CPU 부하는 없었다.
메모리 제한은 64 GiB, swap 한도는 0으로 실행했다.

처리량은 `total_ops / elapsed / 1e6`이다. original의 elapsed 출력은 소수점 3자리,
modified는 소수점 6자리를 사용한다. 과거 페이지 교대 배치 결과는 아래와 modified 문서에서 별도로 구분했다.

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
python3 experiments/microbenchmark/run.py original_cxl
```

두 `_cxl` 버전의 기본값이 위의 0~100% 실험이며 **조건당 1회, 자동 재시도 없음**이다.
`python3 experiments/microbenchmark/run.py modified_cxl`로 같은 설정의 modified를 실행한다.
entry 개수와 측정 비율은 소스 변경 없이 지정한다.

```sh
python3 experiments/microbenchmark/run.py original_cxl --entries 256 --percent 0 50
```

이전의 페이지 교대 배치를 쓰려면 `--stripe-pages 0 --percent 0 50`을 추가한다.
`--dry-run`은 실행할 설정만 출력한다. 새 결과는 `build/runs/`에 실행당 JSON 한 개로 저장한다.
순수 버전은 `run.py original` 또는 `run.py modified`로 각각 1회 실행한다.
이름에 `_cxl`이 없는 버전에는 CXL 비율 옵션을 적용할 수 없다.

각 변경을 직접 비교하려면 다음 명령을 사용한다.

```sh
cd experiments/microbenchmark
diff -u original.cpp original_cxl.cpp
diff -u original.cpp modified.cpp
diff -u modified.cpp modified_cxl.cpp
```

기존 실측 결과는 `results/original.json`의 `sweep`, `interleave`로 구분했으며,
설정·집계·각 실행의 명령·로그·호스트 상태를 함께 담았다.

## 남긴 파일

| 파일 | 역할 |
|---|---|
| `original.cpp`, `original_cxl.cpp` | 순수 원본 / 할당만 변경한 CXL 버전 |
| `modified.cpp`, `modified_cxl.cpp` | 수정 버전 / CXL 배치를 추가한 수정 버전 |
| `original.md`, `modified.md` | 버전별 설정과 결과 |
| `build.py`, `run.py` | 공용 빌드·실행 스크립트 |
| `support.h` | 기존 할당·배치 런타임과 측정 도우미를 합친 공용 구현 한 개 |
| `results/original.json`, `results/modified.json` | 버전별 실측 원자료 |

이전 `support/` 디렉터리, 중복 archive, 별도 config, checksum 검사와 임시 진단 파일은 제거했다.
정리 전 파일은 원자료의 `archive_commit`에 기록된 Git 커밋에서 복원할 수 있다.
