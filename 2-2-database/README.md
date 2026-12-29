# 2-2 Database (2023-2)

DBMS 내부 구조(Slotted Page, B+Tree) 과제의 강의 뼈대 코드.

이 폴더에는 강의에서 받은 뼈대 코드만 있다. `page.cpp`, `btree.cpp`의 핵심 함수(`page::find`, `page::insert`, `page::split`, `page::is_full`, `btree::insert`, `btree::lookup`)는 "Please implement this function" 주석만 있는 빈 함수다. 학생 때 제출한 구현본은 보관하지 않았다.

| 파일 | 내용 |
|------|------|
| `page.cpp` | Slotted Page 뼈대. 레코드 크기, 키, 값을 읽는 함수와 `defrag`, `print`는 들어 있고 검색, 삽입, 분할 함수는 비어 있다 |
| `btree.cpp` | B+Tree 뼈대. 생성자만 있고 삽입과 검색 함수는 비어 있다 |
| `page.hpp`, `btree.hpp` | 강의에서 받은 헤더가 없어 2026-05에 `.cpp`를 보고 다시 만든 헤더. 원래 헤더와 다를 수 있다 |

`main` 함수가 없어 실행 파일로는 빌드되지 않는다. 컴파일만 확인할 수 있다.

```bash
g++ -std=c++17 -c page.cpp btree.cpp
```

삭제와 범위 검색, 디스크 페이지와 버퍼 풀, WAL 복구, 동시 접근을 갖춘 B+Tree 저장 엔진은 이 뼈대와 별개로 2026-11~12에 새로 설계해 [`../2-2-database-advanced`](../2-2-database-advanced)에 따로 두었다. 학부 과제 제출물이 아니며, 그것을 만들면서 이 폴더의 코드는 바꾸지 않았다.
