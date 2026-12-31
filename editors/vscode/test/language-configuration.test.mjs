import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";

const configuration = JSON.parse(readFileSync(
    new URL("../language-configuration.json", import.meta.url),
    "utf8"));
const decrease = new RegExp(
    configuration.indentationRules.decreaseIndentPattern);
const increase = new RegExp(
    configuration.indentationRules.increaseIndentPattern);

// The indent VS Code gives the line after `line`, in tabs,
// when `line` itself sits at `indent`: an onEnter rule wins
// when one matches, otherwise the increase pattern indents
// the next line into the body and every other line keeps
// the current indent. The decrease pattern is what dedents
// END, ELSE, and arm lines to their opener while typing.
function nextIndent(line, indent, after = "") {
    for (const rule of configuration.onEnterRules) {
        if (new RegExp(rule.beforeText).test(line) &&
            (!rule.afterText ||
             new RegExp(rule.afterText).test(after))) {
            if (rule.action.indent === "indent") {
                return indent + 1;
            }
            if (rule.action.indent === "outdent") {
                return indent - 1;
            }
            if (rule.action.indent === "indentOutdent") {
                return [indent + 1, indent];
            }
            return indent;
        }
    }
    return increase.test(line) ? indent + 1 : indent;
}

test("END, ELSE, and arm lines dedent to their opener", () => {
    for (const line of [
        "\t\tEND",
        "\tEND FUNCTION main",
        "\tELSE:",
        "\tELSE IF ready:",
        "\t\tCASE Some(IMMUTABLE VALUE value):",
        "\t\tDEFAULT:",
        "\tEND COMMENT",
        "\t\tEND DESCRIPTION",
    ]) {
        assert.ok(decrease.test(line), `no dedent for ${line}`);
    }
    for (const line of [
        "\tprint(value)",
        "\tIMMUTABLE VALUE VARIABLE total: integer = 0",
        "\tRETURN total",
    ]) {
        assert.ok(!decrease.test(line), `dedent for ${line}`);
    }
});

test("the line after an opener indents into its body", () => {
    assert.equal(nextIndent(
        "PUBLIC FUNCTION main() RETURNS IMMUTABLE VALUE void:", 0), 1);
    assert.equal(nextIndent("\tIF ready:", 1), 2);
    assert.equal(nextIndent("\tELSE:", 1), 2);
    assert.equal(nextIndent("\tELSE IF ready:", 1), 2);
    assert.equal(nextIndent("\tMATCH value:", 1), 2);
    assert.equal(nextIndent(
        "\t\tCASE Some(IMMUTABLE VALUE value):", 2), 3);
    assert.equal(nextIndent("\t\tDEFAULT:", 2), 3);
    assert.equal(nextIndent("COMMENT", 0), 1);
    assert.equal(nextIndent("\tDESCRIPTION", 1), 2);
});

test("the line after END keeps the END line's indent", () => {
    // A sibling after a nested END sits at the END line's
    // indent, one tab inside the enclosing function; an
    // outdent on Enter would put it at column zero.
    assert.equal(nextIndent("\tEND", 1), 1);
    assert.equal(nextIndent("\t\tEND", 2), 2);
    assert.equal(nextIndent("END FUNCTION main", 0), 0);
    assert.equal(nextIndent("\tprint(value)", 1), 1);
});

test("splitting before a closing keyword outdents it", () => {
    // Enter at the end of an opener with END after the
    // cursor: the cursor line indents into the body and
    // the END line outdents to the opener.
    assert.deepEqual(nextIndent("\tIF ready:", 1, " END"), [2, 1]);
    // Enter inside a body with ELSE after the cursor lands
    // the ELSE at the opener indent.
    assert.equal(nextIndent("\t\tprint(value)", 2, "ELSE:"), 1);
    // A match expression CASE and a bare ELSE while typing
    // are not block forms and do not dedent.
    assert.ok(!decrease.test("\t\tCASE value THEN 1"));
    assert.ok(!decrease.test("\t\tELSE"));
});
