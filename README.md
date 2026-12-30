# University Coursework

건국대학교 스마트ICT융합공학과(주전공)·응용통계학과(복수전공) 학부 과정 (2020~2025) 동안 작성한 과제/실습 코드 모음.

과제가 아닌 것은 하나다. [`2-2-database-advanced`](./2-2-database-advanced)는 2026년에 개인적으로 만든 B+Tree 저장 엔진(C++17)으로, WAL 장애 복구와 여러 스레드의 동시 접근을 지원한다.

규모가 큰 졸업 프로젝트 및 팀 프로젝트는 별도 저장소로 분리되어 있다:

- [`jeju-emotion-analysis`](https://github.com/parksungyun0411/jeju-emotion-analysis): 졸업 프로젝트 (제주어 다중감정분류)
- [`liar-game`](https://github.com/parksungyun0411/liar-game): 네트워크 프로그래밍 팀 프로젝트 (라이어 게임)

## 디렉토리 구조

| 학기 | 폴더 | 과목 | 주요 내용 | 언어 |
|------|------|------|----------|------|
| 1-1 | [`1-1-c-programming`](./1-1-c-programming) | C 프로그래밍 | C 기본 문법, 포인터, 배열, 중간/기말 코드 | C |
| 1-2 | [`1-2-python-basics`](./1-2-python-basics) | 프로그래밍을 통한 문제해결 | 조건문·반복문·함수 등 Python 입문 과제 | Python |
| 1-2 | [`1-2-java-programming`](./1-2-java-programming) | Java 프로그래밍 | 배열·Vector 과제, 추상 클래스 퀴즈(2026년 재작성), 미완성 기말 과제 | Java |
| 2-1 | [`2-1-data-structures`](./2-1-data-structures) | 자료구조 및 알고리즘 | Linked List, Stack, Queue 직접 구현 | C |
| 2-1 | [`2-1-system-programming`](./2-1-system-programming) | 시스템 프로그래밍 | fork/pipe 프로세스 통신, 파일 I/O | C |
| 2-2 | [`2-2-algorithms`](./2-2-algorithms) | 알고리즘 | Prim, Dijkstra, Cut Vertex | Java, C++ |
| 2-2 | [`2-2-database`](./2-2-database) | 데이터베이스 | B+Tree, Slotted Page 과제 (제출본이 남아 있지 않아 코드 없음) | - |
| - | [`2-2-database-advanced`](./2-2-database-advanced) | (과제 아님, 2026년 개인 구현) | B+Tree 저장 엔진: 삭제·범위 검색, 버퍼 풀, WAL 복구, 동시성 | C++ |
| 3-1 | [`3-1-statistical-computing`](./3-1-statistical-computing) | 통계전산처리 | Python 통계 기법 구현 (확률분포·검정·회귀) | Python, Jupyter |
| 4-1 | [`4-1-regression-analysis`](./4-1-regression-analysis) | 회귀분석 텀 프로젝트 | 축구 팀 시즌 기록으로 승점을 예측하는 다중회귀 | R |
| 4-2 | [`4-2-nonparametric-statistics`](./4-2-nonparametric-statistics) | 비모수통계학 | 부트스트랩, Kruskal-Wallis 검정, loess·커널 회귀, 의사결정나무 | R |
| 4-2 | [`4-2-multivariate-analysis`](./4-2-multivariate-analysis) | 다변량 자료분석 | 인자분석, 판별분석(LDA·QDA, Fisher 판별) | R |

## 학기별 학습 내용

### 1학년 (2020)
- **1-1 C 프로그래밍**: C 기본 문법, 포인터, 배열, 함수, 중간/기말 시험 코드
- **1-2 Python**: 알고리즘 사고와 기본 문법 (6주차 과제 등)
- **1-2 Java**: 배열과 `Vector`를 쓰는 과제 2개, 추상 클래스와 하위 클래스를 다룬 퀴즈(2026년에 다시 작성), 미완성 기말 과제

### 2학년 (2023)
- **2-1 자료구조**: Linked List, Stack, Queue를 C로 직접 구현
- **2-1 시스템 프로그래밍**: 리눅스 환경, pipe / fork / file I/O
- **2-2 알고리즘**: Prim, Dijkstra, Cut Vertex 알고리즘을 Java/C++로 구현
- **2-2 데이터베이스**: Slotted Page Structure와 B+Tree(DBMS 내부 구조) 과제. 제출본이 남아 있지 않아 코드를 싣지 않음. 2026년에 따로 만든 저장 엔진은 [`2-2-database-advanced`](./2-2-database-advanced)에 있음

### 3학년 (2024)
- **3-1 통계전산처리**: Python으로 통계 기법 구현 (Jupyter Notebook + py 과제)
- *(별도 저장소)* **3-1 네트워크 프로그래밍**: Java Socket 라이어 게임

### 4학년 (2025)
- **4-1 회귀분석 텀 프로젝트**: 축구 팀의 시즌 기록(득실차, 득점, 경기당 슈팅, 점유율, 패스, 공중볼 경합 승리)으로 시즌 승점을 예측하는 다중회귀 (R)
- **4-2 비모수통계학**: 모수·비모수 부트스트랩, Kruskal-Wallis 검정, loess·커널 회귀, 의사결정나무 (R). 윌콕슨 검정 문항(hw1)은 검정까지 풀지 않음
- **4-2 다변량 자료분석**: 인자분석, 판별분석 (R)
- *(별도 저장소)* **4-2 졸업 프로젝트**: 제주어 다중감정분류

## 사용 방법

각 폴더의 README를 참고. 대부분 학습용 스크립트이며, 그대로는 실행되지 않는 파일과 저장소에 없는 데이터는 폴더별 README에 적었다.

## 메모

학부 과정 학습 기록을 보관하는 저장소다. 일부 한국어 변수명/주석/파일명을 포함.

`2-2-database-advanced`는 2026-11~12에 새로 만든 것으로 과제가 아니다. 나머지 코드는 대부분 학생 때 작성한 그대로다. 다만 졸업 뒤인 2026-05-24에 저장소를 올리면서 아래 파일을 고쳤다(커밋 `1c57b5a`, `7af0e32`). 고치기 전 상태는 첫 커밋 `42570c0`에서 볼 수 있다.

- `1-2-java-programming/quiz_ProgrammingLang.java`: 시험 때 끝내지 못한 답안은 문법 오류가 많아 컴파일되지 않았다. 의도를 추정해 파일 전체를 새로 작성했으므로, 지금 파일은 학생 때 쓴 코드가 아니다(2026-10-28에 파일 첫머리에도 같은 내용을 적었다).
- `1-2-java-programming/final_exam.java`: 클래스 선언만 있는 미완성 파일. 파일 이름을 `final.java`에서 바꾸고, 인코딩을 EUC-KR에서 UTF-8로 바꾸고, import 문에 빠진 세미콜론을 붙이고, 클래스 이름에서 한글을 빼고, 설명 주석을 붙였다.
- `1-2-java-programming/hw2.java`, `hw3.java`: `package` 선언을 지웠다.
- `2-2-algorithms/prim_cpp.cpp`: `<bits/stdc++.h>`를 표준 헤더로 바꿨다. 이때 EUC-KR 한글 주석 두 줄이 깨졌고, 2026-10-28에 원래 문구를 UTF-8로 되살렸다.
- `3-1-statistical-computing/hw2.py`: scipy에서 없어진 `sp.sum` 등 4곳을 numpy 함수로 바꿨다.
- `4-2-nonparametric-statistics/final.R`: Windows 절대 경로를 상대 경로로 바꿨다.

2026-12-30에 `2-2-database`에 있던 강의 뼈대 코드를 지웠다. 직접 작성한 구현이 아니기 때문이다. 같은 날 `3-1-statistical-computing/final_notebook.ipynb`의 출력에서 경고문을 지웠고, 코드와 결과는 그대로 두었다.

그 밖의 실행 오류와 틀린 결과(예: Java Prim·Dijkstra의 예외, R 스크립트·노트북의 Windows 경로)는 고치지 않고, 찾은 것을 폴더별 README에 적어 두었다. C, C++, Java, Python 과제는 2026-12-30에 하나씩 실행해 몇 가지 입력을 넣어 봤다(빈 클래스인 `final_exam.java`는 컴파일만). 모든 입력을 확인한 것은 아니다. R 스크립트와 기말 노트북은 돌려 보지 않고 코드만 읽었다.

2026-12-29에 파일 이름, 자바 클래스 이름, 주석과 출력문에서 학번을 지우거나 가렸다. `1-1-c-programming/02.c`는 학번을 담던 변수 값을 0으로 바꿔 출력이 원래와 다르다.

## AI 도구 사용

2026년에 이 저장소의 코드와 문서를 작성하고 고치는 데 AI 코딩 도구(Claude Code)를 썼다. 위 메모에 적은 2026년 수정, `2-2-database-advanced`의 구현과 문서, README 정리가 여기에 든다. 나머지 과제 코드는 대부분 2020~2025년 학생 때 작성한 그대로이고, 2026년에 고치기 전 상태는 첫 커밋 `42570c0`에서 볼 수 있다. `2-2-database-advanced`의 처리량 수치는 `2-2-database-advanced/bench/results/`의 원본 출력에서 다시 확인할 수 있다.
