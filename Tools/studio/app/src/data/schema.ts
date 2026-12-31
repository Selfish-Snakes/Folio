/*
 * The typed description of a data model: what a document may bind, and what the game must supply.
 *
 * One file, UI/schema/<model>.json, from which both sides are produced. The mock a document previews
 * against is generated from it, and so is the C++ base class the game's view model derives from, so
 * the two cannot drift the way a hand-kept mock and a hand-kept header do.
 */

import { parseRml, RmlElement } from '../edit/rml';
import type { Range } from '../edit/rcss';

export type FieldType = 'bool' | 'int' | 'float' | 'string' | 'text' | 'name' | 'enum' | 'array';
export const FIELD_TYPES: FieldType[] = ['bool', 'int', 'float', 'string', 'text', 'name', 'enum', 'array'];

export interface Field {
	type: FieldType;
	/** For an array: a struct named in `structs`, or a scalar type. */
	of?: string;
	/** For an enum: the C++ enum's name. */
	enum?: string;
	/** What the mock holds, which is what the document previews with. */
	sample?: unknown;
	/** The C++ initial value, when it should differ from the type's zero. */
	default?: unknown;
	doc?: string;
	/** Whether the document may write it back, as a `data-value` on an input does. */
	writable?: boolean;
}

export interface Schema {
	model: string;
	/** The C++ class. Its generated base is this name with Base appended. */
	class?: string;
	api?: string;
	category?: string;
	includes?: string[];
	/** Documents that bind this model, for checking the markup against it. */
	documents?: string[];
	/** Set when Unreal wrote the file from an existing class, which is then the source of truth. */
	source?: 'reflected';
	structs?: Record<string, { fields: Record<string, Field> }>;
	/** Object arrays share the type declared by their inner property. Their commands target a live row. */
	objects?: Record<string, { fields: Record<string, Field>; commands?: Record<string, string[]> }>;
	fields: Record<string, Field>;
	/** Each command's parameters, as `type Name`. */
	commands?: Record<string, string[]>;
	/** Restricted models accept only registered calls, with no markup writeback. */
	restricted?: boolean;
	/** Case-sensitive tokens by command and parameter, without native ordinal values. */
	enumTokens?: Record<string, Record<string, string[]>>;
}

interface CommandCall {
	name: string;
	args: string[];
	range: Range;
	row?: RowSource;
	aliases: ReadonlyMap<string, string>;
}

export interface ModelUse {
	/** Root names the markup reads. */
	values: Set<string>;
	/** For each array iterated with `data-for`, the members of a row the markup reads. */
	members: Map<string, Set<string>>;
	/** One arity per name for schema inference. Validation needs every individual call. */
	commands: Map<string, number>;
	calls: CommandCall[];
	writes: { name: string; range: Range }[];
}

export interface Issue {
	severity: 'error' | 'warning';
	name: string;
	message: string;
	range?: Range;
}

/** Names an expression may contain that are not bindings: RmlUi's own, and the transform functions. */
const RESERVED = new Set([
	'true', 'false', 'it', 'it_index', 'ev', 'size',
	'format', 'round', 'ceil', 'floor', 'abs', 'min', 'max', 'clamp', 'to_lower', 'to_upper',
]);

/** Every data attribute that carries an expression. `data-loc` is a translation key and `data-model` a name. */
const EXPRESSION_ATTRIBUTE = /^data-(?:text|value|checked|if|visible|rml|attr-[a-z-]+|attrif-[a-z-]+|class-[a-z-]+|style-[a-z-]+)$/;

function pascal(name: string): string {
	return name.split(/[_\-\s]+/).filter(Boolean).map((part) => part[0].toUpperCase() + part.slice(1)).join('');
}

function decodeEntities(value: string): string {
	// RmlUi decodes numeric references and four named entities in one pass. &apos; is not one of them.
	return value.replace(/&(?:lt|gt|quot|amp|#(?:x[\da-fA-F]{1,8}|\d{1,8}));/g, (entity) => {
		switch (entity) {
			case '&lt;': return '<';
			case '&gt;': return '>';
			case '&quot;': return '"';
			case '&amp;': return '&';
		}
		const code = entity[2] === 'x' ? parseInt(entity.slice(3), 16) : parseInt(entity.slice(2), 10);
		return code > 0 && code <= 0x10ffff ? String.fromCodePoint(code) : entity;
	});
}

/** Quoted strings and nested expressions can contain either separator. */
function splitTopLevel(text: string, separator: ',' | ';'): string[] {
	const parts: string[] = [];
	let start = 0;
	let depth = 0;
	let quote = '';
	for (let i = 0; i < text.length; i++) {
		const c = text[i];
		if (quote) {
			if (c === '\\') i++;
			else if (c === quote) quote = '';
		} else if (c === "'" || c === '"') quote = c;
		else if (c === '(' || c === '[') depth++;
		else if (c === ')' || c === ']') depth--;
		else if (c === separator && depth === 0) {
			parts.push(text.slice(start, i).trim());
			start = i + 1;
		}
	}
	parts.push(text.slice(start).trim());
	return parts;
}

/** The dotted paths an expression reads, with string literals and calls removed. */
function paths(expression: string): string[][] {
	const text = expression.replace(/'(?:\\.|[^'\\])*'|"(?:\\.|[^"\\])*"|\b\d+(?:\.\d*)?[eE][+-]?\d+\b/g, ' ');
	const out: string[][] = [];
	for (const match of text.matchAll(/[A-Za-z_]\w*(?:\s*\.\s*[A-Za-z_]\w*)*/g)) {
		const before = text.slice(0, match.index).trimEnd();
		// A path that continues one already taken, such as the tail after an index: a[0].b
		if (before.endsWith('.')) continue;
		// A name followed by ( is a call, and expressions have no user-defined ones.
		if (text.slice(match.index + match[0].length).trimStart().startsWith('(') && !match[0].includes('.')) continue;
		out.push(match[0].split('.').map((part) => part.trim()));
	}
	return out;
}

interface Scope {
	use: ModelUse | null;
	/** Loop variables in reach, each naming the array it walks. */
	aliases: Map<string, string>;
}

function readExpression(expression: string, scope: Scope) {
	if (!scope.use) return;
	for (const path of paths(expression)) {
		const [root, member] = path;
		const array = scope.aliases.get(root);
		if (array !== undefined) {
			// `r.Label` reads a member of a row. A bare `r` is a row of scalars and reads nothing more.
			if (member && member !== 'size') {
				if (!scope.use.members.has(array)) scope.use.members.set(array, new Set());
				scope.use.members.get(array)!.add(member);
			}
			continue;
		}
		if (!RESERVED.has(root)) scope.use.values.add(root);
	}
}

function emptyUse(): ModelUse {
	return { values: new Set(), members: new Map(), commands: new Map(), calls: [], writes: [] };
}

export interface RowSource {
	alias: string;
	array: string;
}

export function rowDescription(schema: Schema, field: Field | undefined) {
	if (field?.type !== 'array' || !field.of) return undefined;
	return schema.structs?.[field.of] ?? schema.objects?.[field.of];
}

/** A click must identify the nearest explicit loop, without a second meaning for its alias. */
export function rowSource(element: RmlElement | null): RowSource | undefined {
	let source: RowSource | undefined;
	for (let at = element; at; at = at.parent) {
		if (at.attributes.some((attribute) => attribute.name.startsWith('data-alias-'))) return;
		const loop = at.attributes.find((attribute) => attribute.name === 'data-for');
		if (loop) {
			const match = /^\s*([A-Za-z]\w*)\s*(?:,\s*([A-Za-z]\w*)\s*)?:\s*([A-Za-z]\w*)\s*$/.exec(decodeEntities(loop.value));
			if (!match) return;
			const [, alias, index = 'it_index', array] = match;
			if (alias === index || alias === 'true' || alias === 'false') return;
			if (!source) source = { alias, array };
			else if ([alias, index].includes(source.alias) || [alias, index].includes(source.array)) return;
		}
		if (at.attributes.some((attribute) => attribute.name === 'data-model')) break;
	}
	return source;
}

export function rowCommands(schema: Schema, row: RowSource): string[] {
	if (!schema.restricted || Object.hasOwn(schema.fields, row.alias)) return [];
	const field = schema.fields[row.array];
	if (field?.type !== 'array' || !field.of) return [];
	const commands = schema.objects?.[field.of]?.commands;
	return Object.keys(commands ?? {}).filter((name) => commands?.[name].length === 0 && !Object.hasOwn(schema.commands ?? {}, name));
}

/** Reads a document's binding surface: every model it names, and what it asks of each. */
export function extractBindings(text: string): Map<string, ModelUse> {
	const models = new Map<string, ModelUse>();
	const document = parseRml(text);

	const walk = (element: RmlElement, inherited: Scope) => {
		let scope = inherited;
		const attribute = (name: string) => element.attributes.find((entry) => entry.name === name)?.value;

		const model = attribute('data-model');
		if (model) {
			if (!models.has(model)) models.set(model, emptyUse());
			scope = { use: models.get(model)!, aliases: new Map() };
		}

		// `data-for="row : Rows"`, `data-for="row, index : Rows"`, or just `data-for="Rows"`, which names the row `it`.
		const loopAttribute = attribute('data-for');
		if (loopAttribute !== undefined && scope.use) {
			const loop = decodeEntities(loopAttribute);
			const [left, right] = loop.includes(':') ? loop.split(':') : ['it', loop];
			const names = left.split(',').map((part) => part.trim()).filter(Boolean);
			const source = paths(right)[0];
			if (source) {
				readExpression(right, scope);
				// A loop over a member of an outer row, such as `cell : row.Cells`, is not a root array;
				// its rows are then not something a flat schema can describe, so they are left unnamed.
				const array = scope.aliases.has(source[0]) ? '' : source[0];
				const aliases = new Map(scope.aliases);
				aliases.set(names[0] ?? 'it', array);
				if (names[1]) aliases.set(names[1], '');
				scope = { use: scope.use, aliases };
			}
		}

		for (const entry of element.attributes) {
			const range = { from: entry.valueStart, to: entry.valueEnd };
			if (EXPRESSION_ATTRIBUTE.test(entry.name)) {
				readExpression(decodeEntities(entry.value), scope);
				if (entry.name === 'data-value' || entry.name === 'data-checked') {
					scope.use?.writes.push({ name: entry.value.trim(), range });
				}
			} else if (entry.name.startsWith('data-event-') && scope.use) {
				const event = decodeEntities(entry.value).trim();
				const row = entry.name === 'data-event-click' && /^[A-Za-z]\w*\s*\(\s*[A-Za-z]\w*\s*\)\s*;?$/.test(event) ? rowSource(element) : undefined;
				for (const statement of splitTopLevel(event, ';')) {
					const call = /^([A-Za-z_][\w.]*)\s*(?:\((.*)\))?$/s.exec(statement);
					if (call) {
						const inner = (call[2] ?? '').trim();
						const args = inner ? splitTopLevel(inner, ',') : [];
						scope.use.commands.set(call[1], args.length);
						scope.use.calls.push({ name: call[1], args, range, row, aliases: scope.aliases });
						readExpression(inner, scope);
					} else {
						const assignment = /^([\w.]+(?:\s*\[[^\]]+\][\w.]*)*)\s*=(?!=)/.exec(statement);
						if (assignment) scope.use.writes.push({ name: assignment[1], range });
						readExpression(statement, scope);
					}
				}
			}
		}

		// Text directly inside the element, between its children, is where {{ }} lives.
		if (!element.selfClosing && element.tag !== 'style' && element.tag !== 'script') {
			let from = element.openEnd;
			for (const child of [...element.children, null]) {
				const to = child ? child.start : element.closeStart;
				for (const match of text.slice(from, to).matchAll(/\{\{(.+?)\}\}/gs)) readExpression(decodeEntities(match[1]), scope);
				if (child) from = child.end;
			}
		}

		for (const child of element.children) walk(child, scope);
	};

	for (const root of document.roots) walk(root, { use: null, aliases: new Map() });
	return models;
}

function inferScalar(value: unknown, name: string): Field {
	if (typeof value === 'boolean') return { type: 'bool', sample: value };
	if (typeof value === 'number') {
		// A whole number is an int unless the name says it measures something continuous.
		const fractional = !Number.isInteger(value) || /(Fraction|Ratio|Alpha|Opacity|Angle|Scale|Percent|Time|Speed|Delta)$/.test(name);
		return { type: fractional ? 'float' : 'int', sample: value };
	}
	return { type: 'string', sample: typeof value === 'string' ? value : String(value ?? '') };
}

/** A first schema for a model that only has a mock: the mock's values, typed by what they are. */
export function inferSchema(model: string, mock: Record<string, unknown>, documents: string[] = []): Schema {
	const schema: Schema = { model, category: pascal(model), documents, fields: {} };

	for (const [name, value] of Object.entries(mock)) {
		if (Array.isArray(value)) {
			const first = value[0];
			if (first && typeof first === 'object' && !Array.isArray(first)) {
				const struct = `F${pascal(model)}${pascal(name).replace(/s$/, '')}`;
				const fields: Record<string, Field> = {};
				// Every row contributes, since any one of them may leave a member out.
				for (const row of value) {
					for (const [member, entry] of Object.entries(row as Record<string, unknown>)) {
						if (!(member in fields)) {
							const { sample: _sample, ...field } = inferScalar(entry, member);
							fields[member] = field;
						}
					}
				}
				schema.structs = { ...(schema.structs ?? {}), [struct]: { fields } };
				schema.fields[name] = { type: 'array', of: struct, sample: value };
			} else {
				schema.fields[name] = { type: 'array', of: first === undefined ? 'string' : inferScalar(first, name).type, sample: value };
			}
		} else if (value && typeof value === 'object') {
			// A nested object has no counterpart in a reflected class, so it is carried as a sample only.
			schema.fields[name] = { type: 'string', sample: value };
		} else {
			schema.fields[name] = inferScalar(value, name);
		}
	}
	return schema;
}

function zero(field: Field): unknown {
	switch (field.type) {
		case 'bool': return false;
		case 'int': case 'float': case 'enum': return 0;
		case 'array': return [];
		default: return '';
	}
}

/** The mock a schema describes: every field's sample, or its type's zero where none is given. */
export function mockFromSchema(schema: Schema): Record<string, unknown> {
	const mock: Record<string, unknown> = {};
	for (const [name, field] of Object.entries(schema.fields)) mock[name] = field.sample !== undefined ? field.sample : zero(field);
	return mock;
}

/** Keep the stored parameter declarations usable by code generation. Only the UI adds token hints. */
export function commandParameters(schema: Schema, name: string, row?: RowSource): string[] | undefined {
	const declaration = schema.commands?.[name];
	if (!Array.isArray(declaration)) return row && rowCommands(schema, row).includes(name) ? [row.alias] : undefined;
	return declaration.map((parameter) => {
		const tokens = schema.enumTokens?.[name]?.[parameter.split(/\s+/)[1]];
		return tokens ? `${parameter} (${tokens.map((token) => `'${token}'`).join(' | ')})` : parameter;
	});
}

function argumentValue(arg: string): string {
	while (arg.startsWith('(') && arg.endsWith(')')) arg = arg.slice(1, -1).trim();
	return arg;
}

/** The runtime reserves an object row's occurrence token for row dispatch. */
function isObjectRow(schema: Schema, aliases: CommandCall['aliases'], arg: string): boolean {
	const array = aliases.get(arg) ?? /^([A-Za-z]\w*)\s*\[.+\]$/.exec(arg)?.[1];
	const field = array ? schema.fields[array] : undefined;
	return field?.type === 'array' && !!field.of && !!schema.objects?.[field.of];
}

/** Expressions such as event values and row indices are checked against the actual value at dispatch. */
function acceptsArgument(arg: string, type: string, tokens?: string[]): boolean {
	if (!arg) return false;
	if (arg === 'true' || arg === 'false') return type === 'bool';
	// RmlUi starts a numeric factor with a digit or minus. It accepts -.5 but has no exponent syntax.
	if (/^[+".]|^-?(?:\d+(?:\.\d*)?|\.\d+)[eE]/.test(arg)) return false;
	if (/^(?:-?\d+(?:\.\d*)?|-\.\d+)$/.test(arg)) {
		const number = Number(arg);
		// Native float parameters reject overflow and nonzero doubles that underflow to zero.
		if (type === 'float') return Math.abs(number) <= 3.4028234663852886e38 && (number === 0 || Math.fround(number) !== 0);
		return type === 'int' && Number.isInteger(number) && number >= -2147483648 && number <= 2147483647;
	}
	if (/^'(?:\\.|[^'\\])*'$/.test(arg)) {
		const value = arg.slice(1, -1).replace(/\\(['\\])/g, '$1');
		if (value.includes('\0')) return false;
		if (type === 'enum') return tokens?.includes(value) === true;
		// NAME_SIZE includes the terminating null.
		return type === 'string' || (type === 'name' && value.length < 1024);
	}
	return true;
}

/** Checks what documents bind against what a schema declares, in both directions. */
export function validate(schema: Schema, use: ModelUse): Issue[] {
	const issues: Issue[] = [];

	for (const name of [...use.values].sort()) {
		if (!Object.hasOwn(schema.fields, name)) issues.push({ severity: 'error', name, message: `'${name}' is bound in the markup but the model has no such field.` });
	}

	for (const [array, members] of use.members) {
		const field = schema.fields[array];
		if (!field || field.type !== 'array' || !field.of) continue;
		const struct = rowDescription(schema, field);
		if (!struct) continue;
		for (const member of [...members].sort()) {
			if (!Object.hasOwn(struct.fields, member)) issues.push({ severity: 'error', name: `${array}.${member}`, message: `A row of '${array}' has no '${member}'.` });
		}
	}

	for (const { name, args, range, row, aliases } of use.calls) {
		const declared = schema.commands?.[name];
		if (!Array.isArray(declared)) {
			if (row && args[0] === row.alias && rowCommands(schema, row).includes(name)) continue;
			const message = Object.values(schema.objects ?? {}).some((object) => Object.hasOwn(object.commands ?? {}, name))
				? `'${name}' requires a single click call with the current row alias from a permitted list.`
				: `'${name}' is called by the markup but the model declares no such command.`;
			issues.push({ severity: 'error', name, range, message });
		} else if (declared.length !== args.length) {
			issues.push({ severity: 'error', name, range, message: `'${name}' is called with ${args.length} argument(s) but takes ${declared.length}.` });
		} else if (schema.restricted) {
			declared.forEach((parameter, index) => {
				const [type, key] = parameter.split(/\s+/);
				const arg = argumentValue(args[index]);
				if (isObjectRow(schema, aliases, arg) || !acceptsArgument(arg, type, schema.enumTokens?.[name]?.[key])) {
					const expected = commandParameters(schema, name)![index];
					issues.push({ severity: 'error', name, range, message: `'${name}' expects ${expected} for argument ${index + 1}.` });
				}
			});
		}
	}

	if (schema.restricted) {
		for (const { name, range } of use.writes) {
			issues.push({ severity: 'error', name, range, message: `'${name}' is read-only. Use a registered command to request a change.` });
		}
	}

	for (const name of Object.keys(schema.fields).sort()) {
		if (!use.values.has(name)) issues.push({ severity: 'warning', name, message: `'${name}' is declared but nothing binds it.` });
	}

	return issues;
}

/** Folds the uses of one model across several documents into one, since a model can serve many. */
export function mergeUses(uses: ModelUse[]): ModelUse {
	const merged = emptyUse();
	for (const use of uses) {
		for (const value of use.values) merged.values.add(value);
		for (const [array, members] of use.members) {
			if (!merged.members.has(array)) merged.members.set(array, new Set());
			for (const member of members) merged.members.get(array)!.add(member);
		}
		for (const [name, count] of use.commands) merged.commands.set(name, count);
		merged.calls.push(...use.calls);
		merged.writes.push(...use.writes);
	}
	return merged;
}

/** Field names a document could bind at the root of a model, and in a row of each array. */
export function bindableNames(schema: Schema): string[] {
	const names = Object.keys(schema.fields);
	for (const field of Object.values(schema.fields)) {
		const struct = rowDescription(schema, field);
		if (struct) names.push(...Object.keys(struct.fields));
	}
	return [...new Set(names)].sort();
}

export function formatJson(value: unknown): string {
	return JSON.stringify(value, null, '\t') + '\n';
}
