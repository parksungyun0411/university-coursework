# 2-2 Algorithms (2023-2)

그래프 알고리즘 과제 - 최단경로/MST/연결성.

| 파일 | 알고리즘 |
|------|----------|
| `prim.java` | Prim 최소 신장 트리 (Java) |
| `dijkstra.java` | Dijkstra 최단 경로 (Java) |
| `prim_cpp.cpp` | Prim 알고리즘 (C++). 주석 처리된 Dijkstra 두 가지도 들어 있음 |
| `cutvertex.java`, `cutvertex.cpp` | Cut Vertex (단절점) 탐색 - DFS 기반 |

입력은 첫 줄에 정점 수와 간선 수, 이어서 간선마다 `a b w`(Cut Vertex는 `a b`)를 받는다.

```bash
g++ -std=c++17 prim_cpp.cpp -o prim && printf '4 5\n1 2 1\n1 3 4\n2 3 2\n2 4 7\n3 4 3\n' | ./prim
```

`prim.java`와 `dijkstra.java`는 작성 당시 그대로라, 컴파일은 되지만 실행하면 `IndexOutOfBoundsException`이 난다. `prim.java`는 우선순위 큐에 처음 넣을 때, `dijkstra.java`는 두 번째로 넣거나 처음 꺼낼 때 난다(1부터 세는 힙 인덱스와 `ArrayList` 인덱스가 맞지 않음). `prim.java`는 출력 가중치에 방문 표시값 1이 더해지는 문제도 있다.
