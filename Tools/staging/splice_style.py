import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
STAGING = pathlib.Path(__file__).parent
PRIVATE = ROOT / "Source/GraphFormatter/Private"
STYLE = PRIVATE / "GraphFormattingStyle.cpp"
CHOICES = PRIVATE / "GraphFormatterChoices.cpp"
CHOICES_HEADER = PRIVATE / "GraphFormatterChoices.h"
BACKUPS = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/before_style_tables")

PARSE_START = "[[nodiscard]]\nbool ParseBoolean(const FString& Value, bool& OutValue)\n"
PARSE_END = "[[nodiscard]]\nbool SplitRule("
INHERIT_OLD = """\t\tbool bInherit = false;
\t\tif (SplitRule(Line, Key, Value, LineKind) && LineKind != ERuleLineKind::Blank
\t\t\t&& Key.Equals(TEXT("InheritParentConfig"), ESearchCase::IgnoreCase) && ParseBoolean(Value, bInherit))
\t\t{
\t\t\treturn bInherit;
\t\t}
"""
INHERIT_NEW = """\t\tconst bool bInheritLine = SplitRule(Line, Key, Value, LineKind) && LineKind != ERuleLineKind::Blank
\t\t\t\t\t\t\t\t  && Key.Equals(TEXT("InheritParentConfig"), ESearchCase::IgnoreCase);
\t\tif (!bInheritLine) { continue; }
\t\tconst TOptional<bool> Inherit = ParseBoolean(Value);
\t\tif (Inherit.IsSet()) { return Inherit.GetValue(); }
"""
DESCRIBE_BOOLEAN = '[[nodiscard]]\nFString DescribeBoolean(const bool bValue)\n{ return bValue ? TEXT("true") : TEXT("false"); }\n\n'
DESCRIBE_START = "FString FGraphFormattingStyle::DescribeRule(const FString& Key) const\n{\n"
DESCRIBE_END = "FString FGraphFormattingStyle::DescribeRules() const\n"
DESCRIBE_NEW = "FString FGraphFormattingStyle::DescribeRule(const FString& Key) const\n{ return DescribeKnownRule(CanonicalRuleName(Key), *this); }\n"

CHOICE_OLD = """bool ParseNamedChoice(const FString& Text, const TConstArrayView<FGraphNamedChoice> Choices, int32& OutValue)
{
\tconst FString Trimmed = Text.TrimStartAndEnd();
\tfor (const FGraphNamedChoice& Choice : Choices)
\t{
\t\tif (Trimmed.Equals(Choice.Name, ESearchCase::IgnoreCase))
\t\t{
\t\t\tOutValue = Choice.Value;
\t\t\treturn true;
\t\t}
\t}
\tif (!Trimmed.IsNumeric()) { return false; }
\tconst int32 Number = FCString::Atoi(*Trimmed);
\tfor (const FGraphNamedChoice& Choice : Choices)
\t{
\t\tif (Choice.Value == Number)
\t\t{
\t\t\tOutValue = Number;
\t\t\treturn true;
\t\t}
\t}
\treturn false;
}
"""
CHOICE_NEW = """TOptional<int32> ParseNamedChoice(const FString& Text, const TConstArrayView<FGraphNamedChoice> Choices)
{
\tconst FString Trimmed = Text.TrimStartAndEnd();
\tfor (const FGraphNamedChoice& Choice : Choices)
\t{
\t\tif (Trimmed.Equals(Choice.Name, ESearchCase::IgnoreCase)) { return Choice.Value; }
\t}
\tif (!Trimmed.IsNumeric()) { return {}; }
\tconst int32 Number = FCString::Atoi(*Trimmed);
\tfor (const FGraphNamedChoice& Choice : Choices)
\t{
\t\tif (Choice.Value == Number) { return Number; }
\t}
\treturn {};
}
"""
SWITCH_OLD = "\tint32 Value = Fallback;\n\tif (ParseNamedChoice(Text, Choices, Value)) { return Value; }\n"
SWITCH_NEW = "\tconst TOptional<int32> Value = ParseNamedChoice(Text, Choices);\n\tif (Value.IsSet()) { return Value.GetValue(); }\n"
HEADER_OLD = "bool ParseNamedChoice(const FString& Text, TConstArrayView<FGraphNamedChoice> Choices, int32& OutValue);\n"
HEADER_NEW = "TOptional<int32> ParseNamedChoice(const FString& Text, TConstArrayView<FGraphNamedChoice> Choices);\n"


def staged(name):
    return (STAGING / name).read_text(encoding="utf-8").replace("\r\n", "\n").strip("\n") + "\n"


def load(path):
    raw = path.read_bytes().decode("utf-8")
    eol = "\r\n" if "\r\n" in raw else "\n"
    return raw.replace("\r\n", "\n"), eol


def save(path, text, eol):
    path.write_bytes(text.replace("\n", eol).encode("utf-8"))


def replace_once(text, old, new):
    if text.count(old) != 1:
        sys.exit(f"expected one match, found {text.count(old)}: {old[:80]!r}")
    return text.replace(old, new)


def replace_range(text, start_marker, end_marker, new_code, required):
    if text.count(start_marker) != 1:
        sys.exit(f"start marker count {text.count(start_marker)}: {start_marker[:60]!r}")
    start = text.index(start_marker)
    end = text.index(end_marker, start)
    old_body = text[start:end]
    if required not in old_body:
        sys.exit(f"unexpected body at {start_marker[:60]!r}")
    print(f"{start_marker.splitlines()[-1][:70]}: removed {old_body.count(chr(10))}, added {new_code.count(chr(10))}")
    return text[:start] + new_code + "\n" + text[end:]


def splice_style():
    text, eol = load(STYLE)
    if "FlagRules" in text:
        sys.exit("already spliced")
    text = replace_range(text, PARSE_START, PARSE_END, staged("style_rules_new.cpp"), "void ParseRule(")
    text = replace_once(text, INHERIT_OLD, INHERIT_NEW)
    text = replace_once(text, DESCRIBE_BOOLEAN, "")
    text = replace_range(text, DESCRIBE_START, DESCRIBE_END, DESCRIBE_NEW, "GenericInputGroupSpacingScale")
    save(STYLE, text, eol)


def splice_choices():
    text, eol = load(CHOICES)
    text = replace_once(text, CHOICE_OLD, CHOICE_NEW)
    text = replace_once(text, SWITCH_OLD, SWITCH_NEW)
    save(CHOICES, text, eol)
    text, eol = load(CHOICES_HEADER)
    text = replace_once(text, HEADER_OLD, HEADER_NEW)
    save(CHOICES_HEADER, text, eol)


def main():
    BACKUPS.mkdir(parents=True, exist_ok=True)
    for path in (STYLE, CHOICES, CHOICES_HEADER):
        shutil.copy2(path, BACKUPS / path.name)
    splice_style()
    splice_choices()
    print("spliced")


main()
