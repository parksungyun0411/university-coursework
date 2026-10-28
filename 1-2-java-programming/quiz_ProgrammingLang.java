// 2026-05-24에 새로 작성한 파일이다. 시험 때 쓴 원본 답안은 미완성이고 문법 오류가 많아
// 컴파일되지 않았고, 커밋 60e3fc5에 그대로 있다. 이 파일은 원본의 의도를 추정해 다시 쓴 것으로
// 학생 때 작성한 코드가 아니다.
import java.util.Scanner;

abstract class ProgrammingLang {
    public String name;
    abstract void describe();
}

class ProceduralLang extends ProgrammingLang {
    public void describe() {
        System.out.println(name + " is procedural language.");
    }
}

class ObjectOrientedLang extends ProgrammingLang {
    public void describe() {
        System.out.println(name + " is an object-oriented language.");
    }
}

class ScriptLang extends ProgrammingLang {
    public void describe() {
        System.out.println(name + " is a script language.");
    }
}

public class quiz_ProgrammingLang {
    public static void main(String[] args) {
        Scanner scanner = new Scanner(System.in);

        System.out.print("procedural language: ");
        ProceduralLang procedural = new ProceduralLang();
        procedural.name = scanner.next();

        System.out.print("object-oriented language: ");
        ObjectOrientedLang objectOriented = new ObjectOrientedLang();
        objectOriented.name = scanner.next();

        System.out.print("script language: ");
        ScriptLang script = new ScriptLang();
        script.name = scanner.next();

        procedural.describe();
        objectOriented.describe();
        script.describe();
    }
}
