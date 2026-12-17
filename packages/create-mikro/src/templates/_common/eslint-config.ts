export const eslintConfig = `\
import js from "@eslint/js";
import mikrojs from "@mikrojs/eslint-plugin";
import tseslint from "typescript-eslint";

export default [
  js.configs.recommended,
  ...tseslint.configs.recommended,
  {
    files: ["**/*.ts", "**/*.tsx"],
    languageOptions: {
      parserOptions: { projectService: true },
    },
    rules: {
      // Typing ota.config() takes \`interface OtaConfig extends InferRead<...> {}\`.
      "@typescript-eslint/no-empty-object-type": [
        "error",
        { allowInterfaces: "with-single-extends" },
      ],
    },
  },
  ...mikrojs.configs.recommended,
];
`
