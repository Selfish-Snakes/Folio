import unittest

from viewmodel import generate_from_schema


class CommandTypes(unittest.TestCase):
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
