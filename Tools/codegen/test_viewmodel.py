import pathlib
import tempfile
import unittest

from viewmodel import check_documents, generate_from_schema


class CommandTypes(unittest.TestCase):
    def test_object_rows_keep_their_own_class_and_commands(self):
        schema = {
            "model": "menu", "restricted": True,
            "fields": {"Entries": {"type": "array", "of": "UEntry"}},
            "objects": {"UEntry": {"fields": {"Label": {"type": "text"}}, "commands": {"Choose": []}}},
            "documents": ["menu.rml"],
        }
        source, problems = generate_from_schema(schema, "menu.json", "")
        self.assertEqual(problems, [])
        self.assertIn("class UEntry;", source)
        self.assertIn("TArray<TObjectPtr<UEntry>> Entries;", source)
        self.assertNotIn("void Choose(", source)

        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            template = '<div data-for="entry : Entries"><button data-event-click="Choose(entry)">{{ entry.Label }}</button></div>'
            for markup, valid in [
                (template, True),
                (template.replace("Choose(entry)", "  Choose ( entry ) ;"), True),
                (template.replace("entry : Entries", "entry, index : Entries"), True),
                (template.replace("Choose(entry)", "Choose(Entries[0])"), False),
                (template.replace("Choose(entry)", "Choose(entry, 1)"), False),
                (template.replace("Choose(entry)", "Choose(entry); Choose(entry)"), False),
                (template.replace("Choose(entry)", "Unknown(entry)"), False),
                (template.replace("entry", "true"), False),
                (template.replace("entry", "false"), False),
                (template.replace("Choose(entry)", "entry.Choose()"), False),
                (template.replace("click", "change"), False),
                ('<div data-for="entry : Entries">' + template + '</div>', False),
                ('<div data-for="Entries">' + template + '</div>', False),
                ('<div data-for="outer, entry : Entries">' + template + '</div>', False),
                ('<button data-event-click="Choose(entry)"/>' + template, False),
            ]:
                wrapped = '<body data-model="menu">' + markup + '</body>'
                (root / "menu.rml").write_text(wrapped, encoding="utf-8")
                self.assertEqual(check_documents(schema, root) == [], valid, markup)

    def test_symbolic_enum_uses_the_same_argument_type_as_a_string(self):
        schema = {
            "model": "menu", "restricted": True,
            "commands": {"Sort": ["enum Order", "string Label", "int Index"]},
            "enumTokens": {"Sort": {"Order": ["Name", "Weight"]}},
        }
        source, problems = generate_from_schema(schema, "menu.json", "")
        self.assertEqual(problems, [])
        self.assertIn("void Sort(const FString& Order, const FString& Label, int32 Index)", source)

    def test_named_cpp_types_and_enum_fields_keep_their_types(self):
        schema = {
            "model": "menu",
            "fields": {"Order": {"type": "enum", "enum": "EMenuOrder"}},
            "commands": {"Apply": ["EMenuOrder Choice", "bool bSave"]},
        }
        source, problems = generate_from_schema(schema, "menu.json", "")
        self.assertEqual(problems, [])
        self.assertIn("EMenuOrder Order;", source)
        self.assertIn("void Apply(EMenuOrder Choice, bool bSave)", source)


if __name__ == "__main__":
    unittest.main()
