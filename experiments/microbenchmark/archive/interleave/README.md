# 기존 interleave backend 원문

이 두 파일은 weighted stripe 기능을 추가하기 전 runtime의 고정 사본이다. SHA-256은 상위 `provenance.json`에 보존한다. 기존 정책은 0% local, 50% MPOL_INTERLEAVE, 100% target이다. 현재 runtime도 stripe 설정이 0이면 이 동작을 유지한다.
