"""Run under Valgrind with the installed interpreter and -I, independently of Pal."""
import sys

from pydantic import BaseModel, Field


class Group(BaseModel):
    name: str | None = Field(default=None, pattern=r"\S")
    ref: str = Field(default="fact:name", pattern=r"^(fact|case):.+$")
    names: list[str] = Field(default_factory=list)
    number: int = 0


class Batch(BaseModel):
    groups: list[Group]


if __name__ == "__main__":
    assert Batch.model_validate_json('{"groups":[{}]}').groups[0].number == 0
    print(Batch.model_json_schema()["title"])
    assert not any(name == "pal" or name.startswith("pal.") for name in sys.modules)
