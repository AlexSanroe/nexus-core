fn main() {
    let code = ".text\nmain:\n    mov rax, 42\n";
    for t in runex_studio::highlighter::tokenize(code, runex_studio::highlighter::Language::Asm) {
        println!(
            "{:?} {:?} {:?}",
            t.kind,
            &code[t.start..t.end],
            (t.start, t.end)
        );
    }
}
