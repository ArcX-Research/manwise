/* cases: words structure redirections refusals spans limits fuzz */
#include "manwise.h"
#include "shell.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *input, *expected; } example;

static void add(mw_buffer *b, const char *text) { assert(mw_append(b, text, strlen(text))); }
/* Write commands as "depth joined <word>flags literal", notes as "!offset+length". */
static void render(const mw_shell *r, mw_buffer *b) {
    char number[64];
    if (mw_shell_error(r)) { add(b, "error: "); add(b, mw_shell_error(r)); }
    for (size_t i = 0; i < mw_shell_commands(r); i++) {
        const mw_shell_command *c = mw_shell_command_at(r, i);
        if (i) add(b, " ");
        if (*c->joined) { add(b, *c->joined == '\n' ? "NL" : c->joined); add(b, " "); }
        if (c->depth) { snprintf(number, sizeof(number), "%u", c->depth); add(b, number); }
        for (size_t j = 0; j < c->count; j++) {
            const mw_shell_word *w = &c->words[j];
            add(b, "<"); add(b, w->text); add(b, ">");
            if (w->flags & MW_WORD_ASSIGNMENT) add(b, "A");
            if (w->flags & MW_WORD_QUOTED) add(b, "Q");
            if (w->flags & MW_WORD_DYNAMIC) add(b, "D");
            if (w->flags & MW_WORD_GLOB) add(b, "G");
            if (w->flags & MW_WORD_CLIPPED) add(b, "C");
            if (w->flags & (MW_WORD_DYNAMIC | MW_WORD_GLOB)) { snprintf(number, sizeof(number), "%zu", w->literal); add(b, number); }
            else assert(w->literal == strlen(w->text));
        }
    }
    for (size_t i = 0; i < mw_shell_notes(r); i++) {
        const mw_shell_note *n = mw_shell_note_at(r, i);
        snprintf(number, sizeof(number), "%s!%zu+%zu", b->size ? " " : "", n->offset, n->length); add(b, number);
    }
    if (mw_shell_truncated(r)) add(b, " truncated");
}
/* What must hold for any input. */
static void check(const mw_shell *r, const char *input, size_t size) {
    size_t words = 0, stored = 0, commands = mw_shell_commands(r), notes = mw_shell_notes(r);
    assert(commands <= MW_SHELL_COMMANDS && notes <= MW_SHELL_NOTES);
    assert(!mw_shell_command_at(r, commands) && !mw_shell_note_at(r, notes));
    if (mw_shell_error(r)) assert(!commands && !notes && !mw_shell_truncated(r));
    for (size_t i = 0; i < commands; i++) {
        const mw_shell_command *c = mw_shell_command_at(r, i);
        size_t end = c->offset + c->length, last = c->offset;
        assert(c->count && c->assignments <= c->count && c->depth <= MW_SHELL_DEPTH && c->joined);
        assert(c->offset <= size && c->length <= size - c->offset && (!i || c->offset > mw_shell_command_at(r, i - 1)->offset)); /* Never reported twice. */
        words += c->count;
        for (size_t j = 0; j < c->count; j++) {
            const mw_shell_word *w = &c->words[j];
            size_t length = 0;
            while (length <= MW_SHELL_WORD && w->text[length]) length++;
            assert(length <= MW_SHELL_WORD && mw_utf8(w->text, length) && w->literal <= length);
            assert(w->length && w->offset >= last && w->offset <= end && w->length <= end - w->offset);
            last = w->offset + w->length; stored += length;
            assert(((w->flags & MW_WORD_ASSIGNMENT) != 0) == (j < c->assignments));
            if (!(w->flags & (MW_WORD_DYNAMIC | MW_WORD_GLOB))) assert(w->literal == length);
            if (!w->flags && !memchr(input + w->offset, '\\', w->length))
                assert(w->length == length && !memcmp(w->text, input + w->offset, length));
        }
    }
    assert(words <= MW_SHELL_WORDS && stored <= size * (MW_SHELL_DEPTH + 1));
    for (size_t i = 0; i < notes; i++) {
        const mw_shell_note *n = mw_shell_note_at(r, i);
        assert(n->offset <= size && n->length <= size - n->offset && n->reason && *n->reason);
    }
}
/* Parse an exact copy, so that a sanitizer sees any read past the end. */
static mw_shell *parse(const char *input, size_t size) {
    char *copy = malloc(size ? size : 1); assert(copy);
    if (size) memcpy(copy, input, size);
    mw_shell *r = mw_shell_parse(copy, size); assert(r);
    check(r, copy, size); free(copy);
    return r;
}
static void examples(const char *name, const example *table, size_t count) {
    for (size_t i = 0; i < count; i++) {
        size_t size = strlen(table[i].input);
        mw_buffer b = {.limit = MW_SHELL_INPUT * 8U};
        mw_shell *r = parse(table[i].input, size);
        render(r, &b); mw_shell_free(r);
        if (strcmp(b.data ? b.data : "", table[i].expected)) {
            fprintf(stderr, "%s: %s\n  expected %s\n  received %s\n", name, table[i].input, table[i].expected, b.data ? b.data : "");
            abort();
        }
        mw_buffer_free(&b);
        for (size_t n = 0; n < size; n++) mw_shell_free(parse(table[i].input, n)); /* Every truncation is safe. */
    }
    printf("%zu %s cases passed\n", count, name);
}

/* Commands are written "depth joined <word>flags", with A assignment, Q quoted,
 * D dynamic, G glob, C clipped, then the literal prefix when it is not the
 * whole word; NL is a newline and !offset+length a note. */
static const example plain_cases[] = {
    {"", ""},
    {"   \t ", ""},
    {"\n\n \n", ""},
    {"ls", "<ls>"},
    {"ls -l /tmp", "<ls><-l></tmp>"},
    {"  ls\t-l  ", "<ls><-l>"},
    {"tar - -- -x --long=value -I/usr/include +x -9", "<tar><-><--><-x><--long=value><-I/usr/include><+x><-9>"},
    {"git log --format=%H", "<git><log><--format=%H>"},
    {"env A=1 B=2 cmd -x", "<env><A=1><B=2><cmd><-x>"},
    {"sudo -u root ls", "<sudo><-u><root><ls>"},
    {"café —x 😀", "<café><—x><😀>"},
    {"a.b/c:d,e@f%g^h", "<a.b/c:d,e@f%g^h>"},
    {"a=b=c", "<a=b=c>A"},
    {"ls\\", "<ls\\>"},
    {"a\015b", "<a\015b>"},
    {"a\015\nb", "<a\015> NL <b>"},
    {"a\013b \001", "<a\013b><\001>"},
    {"aÂ \302\240b", "<aÂ \302\240b>"},
    {"=", "<=>"},
    {"%s ] }", "<%s><]><}>"},
    {"echo a! !b", "<echo><a!><!b>"},
};
static const example lists_cases[] = {
    {"a | b", "<a> | <b>"},
    {"a|b|c", "<a> | <b> | <c>"},
    {"a |& b", "<a> |& <b>"},
    {"a && b || c", "<a> && <b> || <c>"},
    {"a; b ;c", "<a> ; <b> ; <c>"},
    {"a & b &", "<a> & <b>"},
    {"a &", "<a>"},
    {"a;", "<a>"},
    {"a\nb\n\nc", "<a> NL <b> NL <c>"},
    {"a;\nb", "<a> ; <b>"},
    {"a &&\n\n b", "<a> && <b>"},
    {"a |\n# c\nb", "<a> | <b>"},
    {"a&\\\n&b", "<a> && <b>"},
    {"a|\\\n|b", "<a> || <b>"},
    {"a \\\n| b", "<a> | <b>"},
};
static const example quoting_cases[] = {
    {"'a b' c", "<a b>Q<c>"},
    {"''", "<>Q"},
    {"\"\"", "<>Q"},
    {"a''b", "<ab>Q"},
    {"'a\"b\\'", "<a\"b\\>Q"},
    {"'--name=*.c'", "<--name=*.c>Q"},
    {"\"a b\"c", "<a bc>Q"},
    {"\"a\\qb\"", "<a\\qb>Q"},
    {"\"\\$x \\`y\\` \\\" \\\\\"", "<$x `y` \" \\>Q"},
    {"\"a\\\nb\"", "<ab>Q"},
    {"\"it's\"", "<it's>Q"},
    {"\"*?[a]{b,c}~\"", "<*?[a]{b,c}~>Q"},
    {"a\\ b", "<a b>Q"},
    {"\\-x", "<-x>Q"},
    {"\\*", "<*>Q"},
    {"\\$x", "<$x>Q"},
    {"a\\\nb", "<ab>"},
    {"a \\\n b", "<a><b>"},
    {"\\\nls", "<ls>"},
    {"--fo\\\no=x", "<--foo=x>"},
    {"a\\\n", "<a>"},
    {"\"\\", "error: unterminated double quote"},
    {"a\\\\b", "<a\\b>Q"},
    {"\\é", "<é>Q"},
    {"$'a\\tb\\n'", "<a\tb\n>Q"},
    {"$'\\x41\\101\\u00e9\\U1F600'", "<AAé😀>Q"},
    {"$'\\xc3\\xa9'", "<é>Q"},
    {"$'\\'\\\"\\\\\\?'", "<'\"\\?>Q"},
    {"$'\\a\\b\\e\\E\\f\\r\\v'", "<\007\010\033\033\014\015\013>Q"},
    {"$'\\cA'", "<\001>Q"},
    {"$'\\q'", "<\\q>Q"},
    {"$'\\xff'", "<$'\\xff'>QD0"},
    {"a$'\\0'b", "<a$'\\0'b>QD1"},
    {"$'\\x'", "<$'\\x'>QD0"},
    {"$'\\ud800'", "<$'\\ud800'>QD0"},
    {"$'\\c1'", "<$'\\c1'>QD0"},
    {"$\"hi\"", "<hi>Q"},
    {"\"$'a'\"", "<$'a'>Q"},
    {"a\"b\"'c'\\d$'e'", "<abcde>Q"},
};
static const example expansions_cases[] = {
    {"$x", "<$x>D0"},
    {"--output=\"$dir/x\"", "<--output=$dir/x>QD9"},
    {"a$x", "<a$x>D1"},
    {"\"$x\"y", "<$xy>QD0"},
    {"$x$y", "<$x$y>D0"},
    {"${x}", "<${x}>D0"},
    {"${x:-a b}", "<${x:-a b}>D0"},
    {"a${x:-\"}\"}b", "<a${x:-\"}\"}b>D1"},
    {"\"${x%'}'}\"", "<${x%'}'}>QD0"},
    {"${x:-{a}}", "<${x:-{a}}>D0"},
    {"${x:-\\}}b", "<${x:-\\}}b>D0"},
    {"${#x} $#", "<${#x}>D0<$#>D0"},
    {"$1 $* $@ $# $? $- $$ $! $0", "<$1>D0<$*>D0<$@>D0<$#>D0<$?>D0<$->D0<$$>D0<$!>D0<$0>D0"},
    {"$", "<$>"},
    {"a$ $/ \"$\" $%", "<a$><$/><$>Q<$%>"},
    {"$\\\nx", "<$\\\nx>D0"},
    {"$((1+2))x", "<$((1+2))x>D0"},
    {"$((1+(2*3)))", "<$((1+(2*3)))>D0"},
    {"$[1+2]", "<$[1+2]>D0"},
    {"$[a[1]]", "<$[a[1]]>D0"},
    {"\"$((1))\"", "<$((1))>QD0"},
    {"$x*", "<$x*>DG0"},
    {"*$x", "<*$x>DG0"},
    {"`a`", "<`a`>D0 1<a>"},
    {"\"`a`\"", "<`a`>QD0 1<a>"},
    {"\"${x:-<(a)}\"", "<${x:-<(a)}>QD0"},
    {"${x:-<(a)}", "<${x:-<(a)}>D0 1<a>"},
    {"${x[1]}", "<${x[1]}>D0"},
    {"${x:-$'}'}", "<${x:-$'}'}>D0"},
    {"${a:-${b:-${c}}}", "<${a:-${b:-${c}}}>D0"},
    {"${x:-`a`}", "<${x:-`a`}>D0 1<a>"},
    {"${x//\"$(a)\"/}", "<${x//\"$(a)\"/}>D0 1<a>"},
    {"a \"${u:-`b \\\"c d\\\"`}\"", "<a><${u:-`b \\\"c d\\\"`}>QD0 1<b><\"c>Q<d\">Q"},
    {"a \"${u:-\"`b \\\"c d\\\"`\"}\"", "<a><${u:-\"`b \\\"c d\\\"`\"}>QD0 !9+11"},
    {"a \"${u:-\"`b c`\"}\"", "<a><${u:-\"`b c`\"}>QD0 1<b><c>"},
    {"a ${u:-\"`b \\\"c d\\\"`\"}", "<a><${u:-\"`b \\\"c d\\\"`\"}>D0 1<b><c d>Q"},
    {"a ${u:-`b \\\"c d\\\"`}", "<a><${u:-`b \\\"c d\\\"`}>D0 1<b><\"c>Q<d\">Q"},
    {"a \"$[ `b \\\"c d\\\"` ]\"", "<a><$[ `b \\\"c d\\\"` ]>QD0 1<b><c d>Q"},
    {"a \"$[ (1+`b \\\"c d\\\"`) ]\"", "<a><$[ (1+`b \\\"c d\\\"`) ]>QD0 1<b><c d>Q"},
    {"a $[ `b \\\"c d\\\"` ]", "<a><$[ `b \\\"c d\\\"` ]>D0 1<b><\"c>Q<d\">Q"},
    {"a \"$((`b \\\"c d\\\"`))\"", "<a><$((`b \\\"c d\\\"`))>QD0 1<b><\"c>Q<d\">Q"},
    {"a \"$((\"`b \\\"c d\\\"`\"))\"", "<a><$((\"`b \\\"c d\\\"`\"))>QD0 !7+11"},
    {"a $((\"`b \\\"c d\\\"`\"))", "<a><$((\"`b \\\"c d\\\"`\"))>D0 1<b><c d>Q"},
    {"a \"${u:-$[`b \\\"c d\\\"`]}\"", "<a><${u:-$[`b \\\"c d\\\"`]}>QD0 1<b><\"c>Q<d\">Q"},
    {"a @(\"`b \\\"c d\\\"`\")", "<a><@(\"`b \\\"c d\\\"`\")>G0 1<b><c d>Q"},
    {"a[\"`b \\\"c d\\\"`\"]=1", "<a[\"`b \\\"c d\\\"`\"]=1>AD2 1<b><c d>Q"},
    {"a[${u:-\"`b \\\"c d\\\"`\"}]=1", "<a[${u:-\"`b \\\"c d\\\"`\"}]=1>AD2 !8+11"},
    {"a=(\"`b \\\"c d\\\"`\")", "<a=(\"`b \\\"c d\\\"`\")>AD2 1<b><c d>Q"},
    {"a \"${u:-'$(b)'}\"", "<a><${u:-'$(b)'}>QD0 !8+6"},
    {"a ${u:-'$(b)'}", "<a><${u:-'$(b)'}>D0"},
    {"a \"${u#'x'}\"", "<a><${u#'x'}>QD0"},
    {"a $(( '`b`' ))", "<a><$(( '`b`' ))>D0 !6+5"},
    {"a $(( ${u:-$'`b`'} ))", "<a><$(( ${u:-$'`b`'} ))>D0 !12+5"},
    {"a $(( (${u:-<(b)}) ))", "<a><$(( (${u:-<(b)}) ))>D0"},
};
static const example globs_cases[] = {
    {"*.c", "<*.c>G0"},
    {"a*", "<a*>G1"},
    {"a?b", "<a?b>G1"},
    {"[ab]c", "<[ab]c>G0"},
    {"[ -f x ]", "<[><-f><x><]>"},
    {"[] [a a]", "<[]><[a><a]>"},
    {"[a[b]", "<[a[b]>G0"},
    {"{a,b}", "<{a,b}>G0"},
    {"x{a,b}y", "<x{a,b}y>G1"},
    {"{1..3}", "<{1..3}>G0"},
    {"{} {a} a{ }b", "<{}><{a}><a{><}b>"},
    {"{a,{b}", "<{a,{b}>"},
    {"{a{b,c}", "<{a{b,c}>G2"},
    {"{a,{b,c}}", "<{a,{b,c}}>G0"},
    {"~", "<~>G0"},
    {"~/x", "<~/x>G0"},
    {"~user", "<~user>G0"},
    {"a~ b/~", "<a~><b/~>"},
    {"x=~/a", "<x=~/a>AG2"},
    {"x=a:~", "<x=a:~>AG4"},
    {"--o=~/x", "<--o=~/x>"},
    {"\\~", "<~>Q"},
    {"{a\",\"b}", "<{a,b}>Q"},
    {"http://h/?q=1", "<http://h/?q=1>G9"},
    {"!(a|b)*", "1<a> | 1<b> !6+1"},
    {"echo !(a|b)", "<echo><!(a|b)>G0"},
    {"*(a \"b)\")", "<*(a \"b)\")>G0"},
    {"@(a|$(b))c", "<@(a|$(b))c>G0 1<b>"},
    {"{{{{{{{{{{{{{{{{{{a,b}", "<{{{{{{{{{{{{{{{{{{a,b}>G0"},
};
static const example assignments_cases[] = {
    {"A=1", "<A=1>A"},
    {"A=1 B=\"x y\" cmd", "<A=1>A<B=x y>AQ<cmd>"},
    {"A=1 B=2", "<A=1>A<B=2>A"},
    {"A= cmd", "<A=>A<cmd>"},
    {"A+=1 cmd", "<A+=1>A<cmd>"},
    {"A=$x cmd", "<A=$x>AD2<cmd>"},
    {"A=\"$x\" cmd", "<A=$x>AQD2<cmd>"},
    {"A=* B={a,b} cmd", "<A=*>A<B={a,b}>A<cmd>"},
    {"A=~/x:~ cmd", "<A=~/x:~>AG2<cmd>"},
    {"1A=2 cmd", "<1A=2><cmd>"},
    {"A-B=2 cmd", "<A-B=2><cmd>"},
    {"\"A\"=1 cmd", "<A=1>Q<cmd>"},
    {"A\\\n=1 cmd", "<A=1>A<cmd>"},
    {"cmd A=1", "<cmd><A=1>"},
    {"a[1]=2 cmd", "<a[1]=2>A<cmd>"},
    {"a[1 + 2]=3 cmd", "<a[1 + 2]=3>A<cmd>"},
    {"a[$i]=3", "<a[$i]=3>AD2"},
    {"a[\"k v\"]+=3", "<a[\"k v\"]+=3>AD2"},
    {"a[b]c", "<a[b]c>G1"},
    {"a=(1 2) cmd", "<a=(1 2)>AD2<cmd>"},
    {"a=(1 # )\n $(b) \")\")", "<a=(1 # )\n $(b) \")\")>AD2 1<b>"},
    {"a+=(1)", "<a+=(1)>AD3"},
    {"declare -a a=(1 \"2)\")", "<declare><-a><a=(1 \"2)\")>D2"},
    {"A=1 if", "<A=1>A<if>"},
    {"A=1 >f cmd", "<A=1>A<cmd>"},
    {"A=$(b)", "<A=$(b)>AD2 1<b>"},
};
static const example redirections_cases[] = {
    {"a > f", "<a>"},
    {"a >f", "<a>"},
    {"a >> f", "<a>"},
    {"a < f", "<a>"},
    {"a <<< x", "<a>"},
    {"a <<<\"$(b)\"", "<a> 1<b>"},
    {"a >& f", "<a>"},
    {"a >&2", "<a>"},
    {"a 2>&1", "<a>"},
    {"a <&3", "<a>"},
    {"a <&- b", "<a><b>"},
    {"a 2>&-", "<a>"},
    {"a &> f", "<a>"},
    {"a &>> f", "<a>"},
    {"a >| f", "<a>"},
    {"a <> f", "<a>"},
    {"a 2> f b", "<a><b>"},
    {"a 22>f", "<a>"},
    {"a 2 >f", "<a><2>"},
    {"a x2>f", "<a><x2>"},
    {"a \"2\">f", "<a><2>Q"},
    {"a {fd}>f b", "<a><b>"},
    {"a {fd} >f", "<a><{fd}>"},
    {"a {1}>f", "<a><{1}>"},
    {"> f", ""},
    {"> f a b", "<a><b>"},
    {"2>f a", "<a>"},
    {"a > \"x y\" b", "<a><b>"},
    {"a >$(b) c", "<a><c> 1<b>"},
    {"a > >(b -c) d", "<a><d> 1<b><-c>"},
    {"a >\\\n> f", "<a>"},
    {"a 2>&1 >f -x | b", "<a><-x> | <b>"},
    {"a > f; b", "<a> ; <b>"},
    {"a p <& -x", "<a><p><x>"},
    {"a p 2>& -x q", "<a><p><x><q>"},
    {"a p >&-x", "<a><p><x>"},
    {"a >& \\\n -x", "<a><x>"},
    {"a >& \"-\" x", "<a><x>"},
    {"a 2147483647>f b", "<a><b>"},
    {"a 2147483648>f b", "<a><2147483648><b>"},
    {"a 0002147483647>f b", "<a><b>"},
    {"a 99999999999999999999999>f b", "<a><99999999999999999999999><b>"},
    {"a {v[1]}>f b", "<a><b>"},
    {"{v[1]}>f b", "<b>"},
    {"a {v[\"k\"]}>f b", "<a><b>"},
    {"a {v[$n]}>f b", "<a><b>"},
    {"a {v[$(b)]}>f c", "<a><c> 1<b>"},
    {"a {v[a[0]]}>f b", "<a><b>"},
    {"a {v[]}>f b", "<a><{v[]}><b>"},
    {"a {v[a]b]}>f c", "<a><{v[a]b]}>G2<c>"},
    {"a {v}[1]>f b", "<a><{v}[1]>G3<b>"},
    {"a {1v[1]}>f b", "<a><{1v[1]}>G3<b>"},
    {"a {v[\"]\"]}>f b", "<a> !2+12"},
    {"a {v\\\n[\"k\"]}>f b", "<a> !2+14"},
};
static const example documents_cases[] = {
    {"a <<E", "<a>"},
    {"a <<E b", "<a><b>"},
    {"a <<E\nx\nE\nb", "<a> NL <b>"},
    {"a <<E\nx", "<a>"},
    {"a <<E\nx $(b) `c`\nE\nd", "<a> 1<b> 1<c> NL <d>"},
    {"a <<'E'\n$(b)\nE\nc", "<a> NL <c>"},
    {"a <<\\E\n`b`\nE", "<a>"},
    {"a <<E\n\\$(b) \\`c\\`\nE", "<a>"},
    {"a <<-E\n\tx\n\tE\nb", "<a> NL <b>"},
    {"a <<E\n\tE\nE\nb", "<a> NL <b>"},
    {"a <<E | b\nx\nE\nc", "<a> | <b> NL <c>"},
    {"a <<E <<F\n1\nE\n2 $(b)\nF\nc", "<a> 1<b> NL <c>"},
    {"(a <<E)\nx\nE\nb", "1<a> NL <b>"},
    {"a <<E; (b\nx\nE\n)", "<a> ; 1<b>"},
    {"x=$(a <<E\ny\nE\n)", "<x=$(a <<E\ny\nE\n)>AD2 1<a>"},
    {"$(a <<E\ny\nE)", "<$(a <<E\ny\nE)>D0 1<a>"},
    {"a <<\"E F\"\nx\nE F\nb", "<a> NL <b>"},
    {"a <<E\n\\\nE\nb", "<a> NL <b>"},
    {"a <<E\nx\\\nE\nE\nb", "<a> NL <b>"},
    {"a <<E\nit's \"\nE\nb", "<a> NL <b>"},
    {"a <<\"\"\nx\n\nb", "<a> NL <b>"},
    {"a <<\"E\nF\"\nx\nE\nF\nb", "<a> !2+15"},
    {"a <<$'E\\nF'\nx\nE\nF\nb", "<a> !2+17"},
    {"a <<E\\\nF\nx\nEF\nb", "<a> NL <b>"},
    {"$(a <<E\nx\nE b)\n( c\nE\n)", "<$(a <<E\nx\nE b)>D0 1<a> NL 1<b> NL 1<c> NL 1<E>"},
    {"x=$(a <<E\nhello\nE )\nb", "<x=$(a <<E\nhello\nE )>AD2 1<a> NL <b>"},
    {"x=$( (a <<E\ny\nE) )\nb", "<x=$( (a <<E\ny\nE) )>AD2 2<a> NL <b>"},
    {"$(a <<E\n$(b)\nEx \"q)\"\n)", "<$(a <<E\n$(b)\nEx \"q)\"\n)>D0 1<a> 2<b> NL 1<x><q)>Q"},
    {"$(a <<\\E\ny\nE\\) c)", "<$(a <<\\E\ny\nE\\) c)>D0 1<a> NL 1<)>Q<c>"},
    {"$(a <<E\ny\nE\\\n b)", "<$(a <<E\ny\nE\\\n b)>D0 1<a> NL 1<b>"},
    {"a <(b <<E\ny\nE c)", "<a><<(b <<E\ny\nE c)>D0 1<b> NL 1<c>"},
    {"(a <<E\ny\nE b)\nE\n)", "1<a>"},
    {"$(a <<E <<F\ny\nE F b)\nF\n)", "<$(a <<E <<F\ny\nE F b)\nF\n)>D0 1<a>"},
    {"$(a <<E\ny\nE c\nE\n)", "<$(a <<E\ny\nE c\nE\n)>D0 1<a>"},
    {"a <<E\n${u:-`b \\\"c d\\\"`}\nE", "<a> 1<b><\"c>Q<d\">Q"},
    {"a <<E\n`b \\\"c d\\\"`\nE", "<a> 1<b><\"c>Q<d\">Q"},
    {"a <<E\n${u:-\"`b \\\"c d\\\"`\"}\nE", "<a> !12+11"},
    {"(a <<E)\n$(b)\nE", "1<a> 2<b>"},
    {"(a <<E\n$(b)\nE\n)", "1<a> 2<b>"},
    {"a <<E; (b\n$(c)\nE\n)", "<a> ; 1<b> 2<c>"},
    {"a <<E; ((1+\n1))\nx\nE\nb", "<a> NL <b>"},
};
static const example nesting_cases[] = {
    {"echo $(a)", "<echo><$(a)>D0 1<a>"},
    {"$(a -b)", "<$(a -b)>D0 1<a><-b>"},
    {"a $(b $(c)) d", "<a><$(b $(c))>D0<d> 1<b><$(c)>D0 2<c>"},
    {"a \"$(b \"c d\")\"", "<a><$(b \"c d\")>QD0 1<b><c d>Q"},
    {"a $(b) && c", "<a><$(b)>D0 1<b> && <c>"},
    {"a `b \\`c\\``", "<a><`b \\`c\\``>D0 1<b><`c`>D0 2<c>"},
    {"a \"`b \\\"c d\\\"`\"", "<a><`b \\\"c d\\\"`>QD0 1<b><c d>Q"},
    {"a `b \\\\$c`", "<a><`b \\\\$c`>D0 1<b><$c>Q"},
    {"a <(b) >(c)", "<a><<(b)>D0<>(c)>D0 1<b> 1<c>"},
    {"diff <(a -x) <(b -y)", "<diff><<(a -x)>D0<<(b -y)>D0 1<a><-x> 1<b><-y>"},
    {"x<(a)y", "<x<(a)y>D1 1<a>"},
    {"=(a) b", "<=(a)>D0<b> 1<a>"},
    {"a $()", "<a><$()>D0"},
    {"a ``", "<a><``>D0"},
    {"a $(b | c; d)", "<a><$(b | c; d)>D0 1<b> | 1<c> ; 1<d>"},
    {"a $(b # )\n)", "<a><$(b # )\n)>D0 1<b>"},
    {"a \"$(b \")\")\"", "<a><$(b \")\")>QD0 1<b><)>Q"},
    {"a $(case x in y) b;; esac)", "<a><$(case x in y) b;; esac)>D0 1<b>"},
    {"(a)", "1<a>"},
    {"( a -b ) | c", "1<a><-b> | <c>"},
    {"a && (b; c)", "<a> && 1<b> ; 1<c>"},
    {"((a))", ""},
    {"((a<(b)+1)) && c", "&& <c>"},
    {"$(( $(a) ))", "<$(( $(a) ))>D0 1<a>"},
    {"(a; (b))", "1<a> ; 2<b>"},
    {"a $((1+$(b)))", "<a><$((1+$(b)))>D0 1<b>"},
    {"a $(( (1) + `b` ))", "<a><$(( (1) + `b` ))>D0 1<b>"},
};
static const example reserved_cases[] = {
    {"! a", "<a>"},
    {"! ! a", "<a>"},
    {"!(a)", "1<a>"},
    {"time a", "<a>"},
    {"time -p a -p", "<a><-p>"},
    {"time -- a", "<a>"},
    {"a | time b", "<a> | <time><b>"},
    {"time", ""},
    {"time; a", "; <a>"},
    {"{ a; }", "<a>"},
    {"{ a; } > f | b", "<a> | <b>"},
    {"{ a -b\n}", "<a><-b>"},
    {"if a; then b; fi", "<a> ; <b>"},
    {"if a; then b; elif c; then d; else e; fi", "<a> ; <b> ; <c> ; <d> ; <e>"},
    {"if (a) then b; fi", "1<a> ; <b>"},
    {"if a\nthen\nb\nfi && c", "<a> NL <b> && <c>"},
    {"while a; do b; done", "<a> ; <b>"},
    {"until a; do b; done < f", "<a> ; <b>"},
    {"while a | b; do c -d; done & e", "<a> | <b> ; <c><-d> & <e>"},
    {"for x in a b; do c; done", "<c>"},
    {"for x; do c; done", "<c>"},
    {"for x do c; done", "<c>"},
    {"for x\ndo c; done", "<c>"},
    {"for x\nin a\ndo c; done", "<c>"},
    {"for x in $(a) `b`; do c; done", "1<a> 1<b> <c>"},
    {"for x in a; { c; }", "<c>"},
    {"for ((i=0;i<3;i++)); do a; done", "<a>"},
    {"for ((;;)) { a; }", "<a>"},
    {"select x in a b; do c; done", "<c>"},
    {"case x in a) b;; esac", "<b>"},
    {"case $(a) in (b|c) d ;; *) e;& f) g;;& esac", "1<a> <d> ; <e> ; <g>"},
    {"case x in a) esac; b", "; <b>"},
    {"case x\nin\n# c\na)\nb\n;;\nesac", "<b>"},
    {"case x in esac", ""},
    {"case x in \"a)\"|[)]) b;; esac", "<]> !18+10"},
    {"[[ -f x ]] && a", "&& <a>"},
    {"[[ a < b && ( $(c) ) || ! d ]]; e", "1<c> ; <e>"},
    {"[[ $x =~ ^(a|b c)$ ]] || d", "|| <d>"},
    {"[[ a\n]]", ""},
    {"f() { a; }", "<a> !0+3"},
    {"f ( ) ( a )", "1<a> !0+5"},
    {"function f { a; }; b", "<a> ; <b> !9+1"},
    {"function f() { a; }", "<a> !9+3"},
    {"echo if then fi { } ! time", "<echo><if><then><fi><{><}><!><time>"},
    {"\"if\" a", "<if>Q<a>"},
    {"\\if a", "<if>Q<a>"},
    {"i\\\nf a; then b; fi", "<a> ; <b>"},
    {"{a; }", "<{a> !4+1"},
    {"if a; then { b; (c); }; fi; d", "<a> ; <b> ; 1<c> ; <d>"},
    {"for x \"do\" b; done", "!6+12"},
    {"for x { c; }", "<c>"},
};
static const example comments_cases[] = {
    {"# a", ""},
    {"a # b", "<a>"},
    {"a #b\nc", "<a> NL <c>"},
    {"a#b", "<a#b>"},
    {"a \"#b\"", "<a><#b>Q"},
    {";# a", "!0+4"},
    {"a;# b\nc", "<a> ; <c>"},
    {"a \\\n# b\nc", "<a> NL <c>"},
    {"a # b \\\nc", "<a> NL <c>"},
    {"a # ' \" $(", "<a>"},
};
static const example errors_cases[] = {
    {"a 'b", "error: unterminated single quote"},
    {"a \"b", "error: unterminated double quote"},
    {"a \"b\\\"", "error: unterminated double quote"},
    {"$'a", "error: unterminated $' quote"},
    {"a $(b", "error: unterminated ( or $( command list"},
    {"a `b", "error: unterminated ` command substitution"},
    {"a ${b", "error: unterminated ${ expansion"},
    {"a \"$(b\"", "error: unterminated double quote"},
    {"a \"${b\"", "error: unterminated double quote"},
    {"a $((1", "error: unterminated (( arithmetic"},
    {"(a", "error: unterminated ( or $( command list"},
    {"a <(b", "error: unterminated ( or $( command list"},
    {"((1", "error: unterminated (( arithmetic"},
    {"a=(1", "error: unterminated parenthesis"},
    {"a[1", "error: unterminated [ subscript"},
    {"a ${b:-'}", "error: unterminated single quote"},
    {"a; b '", "error: unterminated single quote"},
    {"a $(b `c)", "error: unterminated ` command substitution"},
    {"a `b \\`", "error: unterminated ` command substitution"},
};
static const example notes_cases[] = {
    {"a &&", "<a> !2+2"},
    {"a |", "<a> !2+1"},
    {"a ||\n", "<a> !2+3"},
    {"{ a;", "<a> !0+4"},
    {"if a; then b", "<a> ; <b> !0+12"},
    {"while a; do", "<a> !0+11"},
    {"case x in a) b", "<b> !0+14"},
    {"f()", "!0+3 !0+3"},
    {"a )", "<a> !2+1"},
    {"; a", "!0+3"},
    {"| a", "!0+3"},
    {"a | | b", "<a> !4+3"},
    {"a ;; b", "<a> !2+4"},
    {"a & ; b", "<a> !4+3"},
    {"a &&; b", "<a> !4+3"},
    {"{ }", "!2+1"},
    {"( )", "!2+1"},
    {"fi", "!0+2"},
    {"a; done", "<a> !3+4"},
    {"{ a; } b", "<a> !7+1"},
    {"(a) b", "1<a> !4+1"},
    {"if a; fi", "<a> !6+2"},
    {"if then a; fi", "!3+10"},
    {"a (b)", "!0+5"},
    {"a b(c)", "<a><b> !3+3"},
    {"{ a; )", "<a> !5+1"},
    {"(a; }", "1<a> !4+1"},
    {"a >", "<a> !2+1"},
    {"a > | b", "<a> !2+5"},
    {"a >>| b", "<a> !2+5"},
    {"coproc a", "!0+8"},
    {"for 1 in a; do b; done", "!4+18"},
    {"for x in a; b", "!12+1"},
    {"case x a", "!7+1"},
    {"case x in a b) c;; esac", "!12+11"},
    {"function", "!8+0"},
    {"[[ a", "!0+4"},
    {"[[ a ; b ]]", "!5+6"},
    {"[[ a # b ]]\n]]", "!5+9"},
    {"a | ! b", "<a> !4+3"},
    {"a ${ b; }", "<a> !2+7"},
    {"a \"${| b; }\"", "<a> !3+9"},
    {"$((a); b)", "!0+9"},
    {"((a); (b)); c", "!0+13"},
    {"a $(b <<E)\nx\nE", "<a> 1<b> !2+12"},
    {"a <<$b c", "<a> !2+6"},
    {"a <<\"$(b)\" c", "<a> !2+10"},
    {"a <<`b`", "<a> !2+5"},
    {"$(a; )) b", "<$(a; )>D0 1<a> !6+3"},
    {"f() ; a", "!0+3 !4+3"},
    {"a; f() b", "<a> ; <b> !3+3"},
    {"for x $(a); do b; done", "1<a> !6+16"},
    {"for x `a` <(b); do c; done", "1<a> !6+20"},
    {"select x \"$(a)\" in b; do c; done", "1<a> !9+23"},
};
static const example depth_cases[] = {
    {"((((((1))))))", ""},
    {"(a;(b;(c;(d))))", "1<a> ; 2<b> ; 3<c> ; 4<d>"},
    {"( ( ( ( a ) ) ) )", "4<a>"},
    {"( ( ( ( ( a \")\" ) ) ) ) ); b", "; <b> !8+9"},
    {"a $(b $(c $(d $(e $(f -x) y)))) z", "<a><$(b $(c $(d $(e $(f -x) y))))>D0<z> 1<b><$(c $(d $(e $(f -x) y)))>D0 2<c><$(d $(e $(f -x) y))>D0 3<d><$(e $(f -x) y)>D0 4<e><$(f -x)>D0<y> !18+7"},
    {"a $(b $(c $(d $(e `f`)))) z", "<a><$(b $(c $(d $(e `f`))))>D0<z> 1<b><$(c $(d $(e `f`)))>D0 2<c><$(d $(e `f`))>D0 3<d><$(e `f`)>D0 4<e><`f`>D0 !18+3"},
    {"a $(b $(c $(d $(e # )\n)))) z", "<a><$(b $(c $(d $(e # )\n))))>D0<z> 1<b><$(c $(d $(e # )\n)))>D0 2<c><$(d $(e # )\n))>D0 3<d><$(e # )\n)>D0 4<e>"},
    {"a $(b $(c $(d $(e \"${f:-$(g)}\" <(h))))) z", "<a><$(b $(c $(d $(e \"${f:-$(g)}\" <(h)))))>D0<z> 1<b><$(c $(d $(e \"${f:-$(g)}\" <(h))))>D0 2<c><$(d $(e \"${f:-$(g)}\" <(h)))>D0 3<d><$(e \"${f:-$(g)}\" <(h))>D0 4<e><${f:-$(g)}>QD0<<(h)>D0 !24+4 !31+4"},
    {"a $(b $(c $(d $(case x in y) e;; esac)))) z", "<a><$(b $(c $(d $(case x in y) e;; esac))))>D0<z> 1<b><$(c $(d $(case x in y) e;; esac)))>D0 2<c><$(d $(case x in y) e;; esac))>D0 3<d><$(case x in y) e;; esac)>D0 4<e>"},
    {"a $(b $(c $(d $(e <<F))))", "<a> 1<b> 2<c> 3<d> 4<e> !14+11"},
    {"a $(b $(c $(d $(e <<<\")\")))) z", "<a><$(b $(c $(d $(e <<<\")\"))))>D0<z> 1<b><$(c $(d $(e <<<\")\")))>D0 2<c><$(d $(e <<<\")\"))>D0 3<d><$(e <<<\")\")>D0 4<e>"},
    {"${a:-${b:-$(c $(d $(e $(f $(g h)))))}}", "<${a:-${b:-$(c $(d $(e $(f $(g h)))))}}>D0 1<c><$(d $(e $(f $(g h))))>D0 2<d><$(e $(f $(g h)))>D0 3<e><$(f $(g h))>D0 4<f><$(g h)>D0 !26+6"},
    {"a <<E; ( ( ( ( ( b\nc\nE\n) ) ) ) )\nd", "<a> !15+19"},
    {"a <<E\nx\nE\n( ( ( ( ( b\n) ) ) ) ); d", "<a> ; <d> !18+5"},
    {"( ( ( (a <<E; (b\nE\n) ) ) ) )\nd", "4<a> !14+16"},
};

/* Spans, as {command} followed by its [words], cut from the input. */
static const example span_cases[] = {
    {" ls  -l ", "{ls  -l}[ls][-l]"},
    {"a 'b c'  \"d\"e; f", "{a 'b c'  \"d\"e}[a]['b c'][\"d\"e]{f}[f]"},
    {"A=1 >x b 2>&1 c 2> y | d", "{A=1 >x b 2>&1 c 2> y}[A=1][b][c]{d}[d]"},
    {"<x a", "{<x a}[a]"},
    {"3<x a", "{3<x a}[a]"},
    {"a $(b -c) d", "{a $(b -c) d}[a][$(b -c)][d]{b -c}[b][-c]"},
    {"a `b \\`c \\$d\\` e`", "{a `b \\`c \\$d\\` e`}[a][`b \\`c \\$d\\` e`]{b \\`c \\$d\\` e}[b][\\`c \\$d\\`][e]{c \\$d}[c][\\$d]"},
    {"{ caf\303\251 \303\251; } >f; (x y)", "{caf\303\251 \303\251}[caf\303\251][\303\251]{x y}[x][y]"},
    {"a <<E b\n$(c d)\nE\nf", "{a <<E b}[a][b]{c d}[c][d]{f}[f]"},
    {"a \\\n b\\\nc # d", "{a \\\n b\\\nc}[a][b\\\nc]"},
    {">$(a) b", "{>$(a) b}[b]{a}[a]"},
    {"$'\\xff' a", "{$'\\xff' a}[$'\\xff'][a]"},
};
static void spans(void) {
    size_t count = sizeof(span_cases) / sizeof(span_cases[0]);
    for (size_t i = 0; i < count; i++) {
        const char *input = span_cases[i].input;
        mw_buffer b = {.limit = 4096};
        mw_shell *r = parse(input, strlen(input)); assert(!mw_shell_error(r));
        for (size_t k = 0; k < mw_shell_commands(r); k++) {
            const mw_shell_command *c = mw_shell_command_at(r, k);
            add(&b, "{"); assert(mw_append(&b, input + c->offset, c->length)); add(&b, "}");
            for (size_t j = 0; j < c->count; j++) {
                add(&b, "["); assert(mw_append(&b, input + c->words[j].offset, c->words[j].length)); add(&b, "]");
            }
        }
        if (!b.data || strcmp(b.data, span_cases[i].expected)) {
            fprintf(stderr, "spans: %s\n  expected %s\n  received %s\n", input, span_cases[i].expected, b.data ? b.data : "");
            abort();
        }
        mw_buffer_free(&b); mw_shell_free(r);
    }
    printf("%zu span cases passed\n", count);
}

/* prefix, then unit repeated count times, then suffix. */
static mw_shell *repeated(const char *prefix, const char *unit, size_t count, const char *suffix) {
    mw_buffer b = {.limit = MW_SHELL_INPUT * 2U};
    add(&b, prefix);
    for (size_t i = 0; i < count; i++) add(&b, unit);
    add(&b, suffix);
    mw_shell *r = parse(b.data, b.size); mw_buffer_free(&b);
    return r;
}
static void refused(const char *input, size_t size, const char *reason) {
    mw_shell *r = parse(input, size);
    assert(mw_shell_error(r) && strstr(mw_shell_error(r), reason)); mw_shell_free(r);
}
static void noted(mw_shell *r, const char *reason) {
    int found = 0;
    assert(!mw_shell_error(r));
    for (size_t i = 0; i < mw_shell_notes(r); i++) found |= strstr(mw_shell_note_at(r, i)->reason, reason) != NULL;
    assert(found); mw_shell_free(r);
}
static void limits(void) {
    char line[MW_SHELL_INPUT + 1]; memset(line, 'x', sizeof(line));
    mw_shell *r = parse(line, MW_SHELL_INPUT);
    assert(!mw_shell_error(r) && mw_shell_commands(r) == 1 && !mw_shell_truncated(r));
    const mw_shell_word *w = mw_shell_command_at(r, 0)->words;
    assert(w->flags == MW_WORD_CLIPPED && w->length == MW_SHELL_INPUT && strlen(w->text) == MW_SHELL_WORD); mw_shell_free(r);
    refused(line, sizeof(line), "too long");
    refused("a\0b", 3, "NUL");
    refused("a \xc0\xaf", 4, "UTF-8"); refused("\xed\xa0\x80", 3, "UTF-8"); refused("a \xc3", 3, "UTF-8");
    r = mw_shell_parse(NULL, 0); assert(!mw_shell_error(r) && !mw_shell_commands(r)); mw_shell_free(r);
    mw_shell_free(NULL);

    /* Words are clipped between characters, and certainty follows the clip. */
    r = repeated("", "y", MW_SHELL_WORD, ""); w = mw_shell_command_at(r, 0)->words;
    assert(!w->flags && w->literal == MW_SHELL_WORD); mw_shell_free(r);
    r = repeated("", "y", MW_SHELL_WORD - 1, "\xc3\xa9z"); w = mw_shell_command_at(r, 0)->words;
    assert(w->flags == MW_WORD_CLIPPED && strlen(w->text) == MW_SHELL_WORD - 1 && w->literal == MW_SHELL_WORD - 1); mw_shell_free(r);
    r = repeated("", "y", 300, "$x*"); w = mw_shell_command_at(r, 0)->words;
    assert(w->flags == (MW_WORD_CLIPPED | MW_WORD_DYNAMIC | MW_WORD_GLOB) && w->literal == MW_SHELL_WORD); mw_shell_free(r);
    r = repeated("ab$x", "y", 300, ""); w = mw_shell_command_at(r, 0)->words;
    assert(w->flags == (MW_WORD_CLIPPED | MW_WORD_DYNAMIC) && w->literal == 2); mw_shell_free(r);

    r = repeated("", "a;", MW_SHELL_COMMANDS, "");
    assert(mw_shell_commands(r) == MW_SHELL_COMMANDS && !mw_shell_truncated(r) && !mw_shell_notes(r)); mw_shell_free(r);
    r = repeated("", "a;", MW_SHELL_COMMANDS, "b -c $(d)");
    assert(mw_shell_commands(r) == MW_SHELL_COMMANDS && mw_shell_truncated(r));
    assert(mw_shell_note_at(r, 0)->offset == 2 * MW_SHELL_COMMANDS); noted(r, "limit");
    r = repeated("", "a;", 100, "b 'c"); assert(mw_shell_error(r)); mw_shell_free(r); /* Still read to the end. */
    r = repeated("a", " b", MW_SHELL_WORDS - 1, "");
    assert(mw_shell_command_at(r, 0)->count == MW_SHELL_WORDS && !mw_shell_truncated(r)); mw_shell_free(r);
    r = repeated("a", " b", MW_SHELL_WORDS, "; c");
    assert(mw_shell_commands(r) == 1 && mw_shell_command_at(r, 0)->count == MW_SHELL_WORDS && mw_shell_truncated(r)); noted(r, "limit");
    r = repeated("", "f() { :; };", MW_SHELL_NOTES, ""); assert(mw_shell_notes(r) == MW_SHELL_NOTES && !mw_shell_truncated(r)); mw_shell_free(r);
    r = repeated("", "f() { :; };", MW_SHELL_NOTES + 1, ""); assert(mw_shell_notes(r) == MW_SHELL_NOTES && mw_shell_truncated(r)); mw_shell_free(r);
    noted(repeated("", "{ ", 65, "a"), "nested too deeply");
    noted(repeated("a", " <<E", 9, ""), "too many here-documents");
    r = repeated("a", " <<E", 8, ""); assert(!mw_shell_notes(r)); mw_shell_free(r);

    /* Nesting that follows the input all the way down. */
    static const char *const openers[] = {"(", "$(", "`", "\"$(", "${a:-", "\"${a:-", "$((", "<(", "[", "a[", "$[", "{ ", "if ",
        "a=(", "!(", "case ", "[[ ", "((", "x{", "f()", "<<E ", "time ", "! ", "\\\n", "=.", "a(", "$'", "@("};
    for (size_t i = 0; i < sizeof(openers) / sizeof(openers[0]); i++) {
        size_t most = MW_SHELL_INPUT / strlen(openers[i]);
        mw_shell_free(repeated("", openers[i], most, "")); mw_shell_free(repeated("", openers[i], most - 1, "a"));
    }
    r = repeated("a ", "${b:-", 600, ""); assert(mw_shell_error(r)); mw_shell_free(r);

    /* The text of a word is kept at every depth, at most once in each. */
    static const char *const headers[] = {"", "a ", "for x ", "for x in ", "select x ", "case ", "case x in ", "a <<", "a >", "a=", "a[", "[[ ", "function "};
    for (size_t i = 0; i < sizeof(headers) / sizeof(headers[0]); i++) for (size_t depth = 1; depth <= MW_SHELL_DEPTH + 2; depth++)
        for (size_t n = 90; n <= MW_SHELL_INPUT - 32; n += n < 260 ? 1 : 767) {
            size_t size = strlen(headers[i]);
            memcpy(line, headers[i], size);
            for (size_t k = 0; k < depth; k++) { line[size++] = '$'; line[size++] = '('; }
            memset(line + size, 'a', n); size += n;
            memset(line + size, ')', depth); size += depth;
            mw_shell_free(parse(line, size));
        }

    /* Each reason names what was not understood. */
    static const example reasons[] = {
        {"a )", "unexpected token"}, {"a &&", "missing"}, {"{ a;", "not closed"}, {"[[ a", "not closed"}, {"a >", "no target"},
        {"f() { a; }", "function"}, {"coproc a", "coproc"}, {"a ${ b; }", "${ command; }"}, {"((a); b)", "not arithmetic"},
        {"a $(b <<E)\nx\nE", "cannot be located"}, {"a <<$b", "delimiter"}, {"a <<'E\nF'", "delimiter"}, {"a {v[\"]\"]}>f", "redirection"},
        {"a \"${b:-'$(c)'}\"", "context"}, {"a \"${b:-\"`c \\\"d\\\"`\"}\"", "context"}, {"a <<E; ( ( ( ( ( b\nE\n) ) ) ) )", "body starts inside"}, {"( ( ( ( ( a ) ) ) ) )", "too deeply"},
        {"a $(b $(c $(d $(e `f`))))", "too deeply"}, {"a <<E b=(1\n2)\nE", "array"},
        {"a $(b $(c $(d $(e $(case x in x) f;; esac)))))", "too deeply"}, {"a $(b $(c $(d $(e $(f <<E\n)\nE\n)))))", "too deeply"}};
    for (size_t i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++)
        noted(parse(reasons[i].input, strlen(reasons[i].input)), reasons[i].expected);
    puts("input, table and nesting limit checks passed");
}

/* A long line that nests properly, so that its words are kept at every depth. */
static size_t nested(uint32_t *state, char *data, size_t capacity);
static uint32_t random_word(uint32_t *state) {
    *state = *state * 1664525U + 1013904223U;
    return *state >> 8; /* The low bits of this generator repeat quickly. */
}
static size_t nested(uint32_t *state, char *data, size_t capacity) {
    static const char *const starts[] = {"", "for x ", "for x in ", "select x ", "case ", "case x in ", "a[", "a=", "a <<", "a >", "a <<E; ", "[[ ", "{v["};
    static const struct { const char *open, *close; } pairs[] = {{"$(", ")"}, {"$(", ")"}, {"$(", ")"}, {"\"$(", ")\""}, {"<(", ")"}, {"( ", " )"},
        {"${u:-", "}"}, {"$((", "))"}, {"b=(", ")"}, {"`", "`"}, {"$(a ", " b)"}, {"$(for x ", "; do b; done)"}, {"\"", "\""}, {"$(a <<E\n", "\nE )"}};
    size_t open[12], depth = random_word(state) % 12, n = 0, tail = 0;
    const char *start = starts[random_word(state) % (sizeof(starts) / sizeof(starts[0]))];
    n = strlen(start); memcpy(data, start, n);
    for (size_t i = 0; i < depth; i++) {
        open[i] = random_word(state) % (sizeof(pairs) / sizeof(pairs[0]));
        size_t size = strlen(pairs[open[i]].open);
        memcpy(data + n, pairs[open[i]].open, size); n += size; tail += strlen(pairs[open[i]].close);
    }
    size_t body = random_word(state) % 4 ? random_word(state) % 400 : random_word(state) % (capacity - n - tail);
    uint32_t space = random_word(state) % 3 ? 0 : 1 + random_word(state) % 60;
    for (size_t i = 0; i < body; i++) data[n++] = space && random_word(state) % space == 0 ? ' ' : 'a';
    while (depth--) { size_t size = strlen(pairs[open[depth]].close); memcpy(data + n, pairs[open[depth]].close, size); n += size; }
    return n;
}
static void fuzz(void) {
    static const char *const fragments[] = {" ", " ", "\n", "\t", ";", "&", "|", "&&", "||", "|&", ";;", ";&", "(", ")", "((", "))",
        "$(", "`", "\\`", "\\", "\\\n", "'", "\"", "$'", "$\"", "${", "}", "${x:-", "$x", "$((", "$[", "[", "]", "[[ ", " ]]", "<", ">", ">>",
        "<<", "<<-", "<<<", "<<E\n", "\nE\n", "\n\tE\n", "E", ">&", "&>", "2>", "{fd}>", "-", "<(", ">(", "{", "{ ", " }", "; }", "{a,b}", "{1..3}",
        "*", "?", "~", "=", "+=", "A=", "a[", "a=(", "@(", "!(", "#", " # ", "! ", "time ", "-p ", "if ", " then ", " elif ", " else ", " fi",
        "while ", "until ", " do ", " done", "for x ", "in ", "select x ", "case x in ", "esac", "function ", "f()", "coproc ", "ls", " -l",
        " --long=value", "\\x41", "\\xff", "\\0", "\\u00e9", "\303\251", "\360\237\230\200", "\r", "\001", "a", "b", "1", "'q r'", "\"q $x\""};
    const size_t count = sizeof(fragments) / sizeof(fragments[0]), total = 200000;
    static char data[MW_SHELL_INPUT + 64];
    uint32_t state = 0x7368656cU;
    size_t read = 0, found = 0, refusals = 0;
    for (size_t i = 0; i < total; i++) {
        size_t n = 0, kind = i % 8, most = i % 256 == 1 ? sizeof(data) - 32 : random_word(&state) % 96;
        if (kind == 3) n = nested(&state, data, MW_SHELL_INPUT);
        else while (n < most) {
            uint32_t r = random_word(&state);
            if (kind == 0) data[n++] = (char)(r >> 8);                             /* Any byte. */
            else if (kind == 1 && i % 256 != 1) data[n++] = (char)(32 + r % 95);  /* Printable ASCII. */
            else if (kind == 2 && r % 16 == 0) data[n++] = (char)(r >> 8);         /* Damaged fragments. */
            else { const char *f = fragments[r % count]; size_t size = strlen(f); memcpy(data + n, f, size); n += size; }
        }
        mw_shell *r = parse(data, n);
        if (mw_shell_error(r)) refusals++; else { read++; found += mw_shell_commands(r); }
        mw_shell_free(r);
    }
    assert(read > total / 8 && found > total / 8 && refusals > total / 8); /* The mix reaches both outcomes. */
    printf("%zu deterministic inputs passed: %zu read, %zu commands, %zu refused\n", total, read, found, refusals);
}

int main(int argc, char **argv) {
    static const struct { const char *mode, *name; const example *table; size_t count; } tables[] = {
        {"words", "plain", plain_cases, sizeof(plain_cases) / sizeof(plain_cases[0])},
        {"structure", "lists", lists_cases, sizeof(lists_cases) / sizeof(lists_cases[0])},
        {"words", "quoting", quoting_cases, sizeof(quoting_cases) / sizeof(quoting_cases[0])},
        {"words", "expansions", expansions_cases, sizeof(expansions_cases) / sizeof(expansions_cases[0])},
        {"words", "globs", globs_cases, sizeof(globs_cases) / sizeof(globs_cases[0])},
        {"words", "assignments", assignments_cases, sizeof(assignments_cases) / sizeof(assignments_cases[0])},
        {"redirections", "redirections", redirections_cases, sizeof(redirections_cases) / sizeof(redirections_cases[0])},
        {"redirections", "documents", documents_cases, sizeof(documents_cases) / sizeof(documents_cases[0])},
        {"structure", "nesting", nesting_cases, sizeof(nesting_cases) / sizeof(nesting_cases[0])},
        {"structure", "reserved", reserved_cases, sizeof(reserved_cases) / sizeof(reserved_cases[0])},
        {"structure", "comments", comments_cases, sizeof(comments_cases) / sizeof(comments_cases[0])},
        {"refusals", "errors", errors_cases, sizeof(errors_cases) / sizeof(errors_cases[0])},
        {"refusals", "notes", notes_cases, sizeof(notes_cases) / sizeof(notes_cases[0])},
        {"structure", "depth", depth_cases, sizeof(depth_cases) / sizeof(depth_cases[0])},
    };
    const char *mode = argc > 1 ? argv[1] : "all";
    int all = !strcmp(mode, "all"), known = all;
    for (size_t i = 0; i < sizeof(tables) / sizeof(tables[0]); i++)
        if (all || !strcmp(mode, tables[i].mode)) { examples(tables[i].name, tables[i].table, tables[i].count); known = 1; }
    if (all || !strcmp(mode, "spans")) { spans(); known = 1; }
    if (all || !strcmp(mode, "limits")) { limits(); known = 1; }
    if (all || !strcmp(mode, "fuzz")) { fuzz(); known = 1; }
    return known ? 0 : 2;
}
