# 3-1 Statistical Computing (2024-1, 통계전산처리)

Python으로 통계 기법 구현 - 확률 분포, 가설 검정, 회귀.

| 파일 | 내용 |
|------|------|
| `hw2.py` | 과제 2 |
| `hw3.py` | 과제 3 |
| `final_notebook.ipynb` | 기말 (Jupyter Notebook) - 종합 통계 분석 |
| `source_notes.txt` | 노트북용 import·설정 코드 조각 (강의 노트 아님) |

```bash
jupyter notebook final_notebook.ipynb
```

`hw2.py`와 `hw3.py`는 2026-12-30에 numpy 2.5, scipy 1.18, pandas 3.0으로 돌려 오류가 없는 것을 확인했다. `hw2.py`는 계산식만 있고 `print`가 없어서, 스크립트로 돌리면 아무것도 출력하지 않는다.

> 기말 노트북은 작성 당시 바탕화면 경로의 `data.csv`(기상청 기온 자료)와 `data1.csv`(온실가스 배출량 자료)를 읽는다. 두 파일은 저장소에 없다. 저장된 출력에서 라이브러리 경고문만 2026-12-30에 지웠다. 그래프의 한글 일부가 깨져 보이는 것은 실행한 환경의 글꼴에 한글이 없었기 때문이다.
