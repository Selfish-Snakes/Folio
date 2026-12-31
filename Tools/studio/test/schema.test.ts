import { describe, expect, it } from 'vitest';
import { extractBindings, inferSchema, mergeUses, mockFromSchema, Schema, validate } from '../app/src/data/schema';

const document = `<rml>
<head><style>.a { top: 1dp; }</style></head>
<body data-model="pause" data-class-closing="!bOpen">
	<div class="screen" data-if="bAlive">
		<div class="title">{{ Title }}</div>
		<div class="crumb" data-if="Page != 0">{{ format('%s', Title) }}</div>
		<div class="row" data-for="r : Rows" data-attr-id="'row' + it_index" data-class-off="!r.bEnabled"
			data-event-click="Take(it_index)">
			<div class="name">{{ r.Label }}</div>
			<div class="arrow" data-event-click="Step(it_index, -1)"/>
			<div class="fill" data-style-width="(r.Fraction * 100) + '%'"/>
		</div>
		<div data-model="holo" data-style-opacity="Glow">{{ Caption }}</div>
		<div data-if="Count &gt; 0 &amp;&amp; bReady" data-loc="not_a_binding" data-event-click="Back"/>
	</div>
</body>
</rml>`;

describe('bindings', () => {
	const models = extractBindings(document);
	const pause = models.get('pause')!;

	it('finds every model a document names', () => {
		expect([...models.keys()]).toEqual(['pause', 'holo']);
	});

	it('reads root values, without literals, calls, reserved names or loop variables', () => {
		expect([...pause.values].sort()).toEqual(['Count', 'Page', 'Rows', 'Title', 'bAlive', 'bOpen', 'bReady']);
	});

	it('attributes a loop variable to the array it walks', () => {
		expect([...pause.members.get('Rows')!].sort()).toEqual(['Fraction', 'Label', 'bEnabled']);
	});

	it('reads commands with the arity at the call', () => {
		expect(Object.fromEntries(pause.commands)).toEqual({ Take: 1, Step: 2, Back: 0 });
	});

	it('keeps a nested model to itself', () => {
		expect([...models.get('holo')!.values].sort()).toEqual(['Caption', 'Glow']);
	});
});

describe('schema', () => {
	const mock = {
		bAlive: true,
		Page: 2,
		Title: 'AUDIO',
		Rows: [{ Label: 'VOLUME', bEnabled: true, Fraction: 0.8, Position: 8 }, { Label: 'MUSIC', bEnabled: true, Fraction: 1, Position: 5, bBar: true }],
	};
	const schema = inferSchema('pause', mock, ['UI/screens/menu/pause.rml']);

	it('infers types from a mock, and a row struct from every row', () => {
		expect(schema.fields.bAlive.type).toBe('bool');
		expect(schema.fields.Page.type).toBe('int');
		expect(schema.fields.Title.type).toBe('string');
		expect(schema.fields.Rows).toMatchObject({ type: 'array', of: 'FPauseRow' });
		expect(Object.keys(schema.structs!.FPauseRow.fields)).toEqual(['Label', 'bEnabled', 'Fraction', 'Position', 'bBar']);
		expect(schema.structs!.FPauseRow.fields.Fraction.type).toBe('float');
		expect(schema.structs!.FPauseRow.fields.Position.type).toBe('int');
	});

	it('gives back the mock it was inferred from', () => {
		expect(mockFromSchema(schema)).toEqual(mock);
	});

	it('reports what the markup binds and the model lacks, and the reverse', () => {
		const issues = validate(schema, extractBindings(document).get('pause')!);
		const errors = issues.filter((issue) => issue.severity === 'error').map((issue) => issue.name).sort();
		expect(errors).toEqual(['Back', 'Count', 'Step', 'Take', 'bOpen', 'bReady']);
		expect(issues.filter((issue) => issue.severity === 'warning')).toEqual([]);

		const declared = { ...schema, commands: { Take: ['int Index'], Step: ['int Index'], Back: [] } };
		const arity = validate(declared, extractBindings(document).get('pause')!).filter((issue) => issue.name === 'Step');
		expect(arity[0].message).toContain('2 argument(s) but takes 1');
	});
});

describe('restricted commands', () => {
	const schema: Schema = {
		model: 'menu', source: 'reflected', restricted: true,
		fields: { Page: { type: 'int' }, bReady: { type: 'bool' }, Items: { type: 'array' } },
		commands: {
			Leave: [], Sort: ['enum Order'], Select: ['int Index'], Update: ['bool Enabled', 'float Gain', 'string Label', 'name Id'],
		},
		enumTokens: { Sort: { Order: ['Name', 'Weight'] } },
	};
	const read = (xml: string) => extractBindings(`<body data-model="menu">${xml}</body>`).get('menu')!;
	const event = (statement: string) => read(`<button data-event-click="${statement}"/>`);
	const errors = (use: ReturnType<typeof read>, model = schema) => validate(model, use).filter((issue) => issue.severity === 'error');

	it('keeps every call, including an earlier error in a repeated command or another document', () => {
		const use = mergeUses([event("Select(1, 2); Leave; SetPage(2); Select(1)"), event("Select(3); SetReady")]);
		expect(errors(use).map((issue) => issue.name)).toEqual(['Select', 'SetPage', 'SetReady']);
		expect(errors(event('Leave; toString(); leave()')).map((issue) => issue.name)).toEqual(['toString', 'leave']);
	});

	it('accepts quoted tokens, separators in strings, nested transforms and dynamic expressions', () => {
		expect(errors(event("Sort('Weight'); Update(true, -0.5, 'a, b; c', 'gain'); Leave()"))).toEqual([]);
		expect(errors(event("Update(bReady, max(0, Page), 'gain', ev.value); Sort(ev.value); Select(it_index)"))).toEqual([]);
		expect(errors(event("Select(Page == 0 ? 1 : 2); Sort(&#39;Name&#x27;)"))).toEqual([]);
		expect(errors(event("Select(-2147483648); Update(false, 1, 'a,&quot;b&quot;', 'slot')"))).toEqual([]);
		expect(errors(event("Update(true, -.5, 'it\\'s a, b; c', 'gain'); Select(2147483647)"))).toEqual([]);
	});

	it.each([
		"Sort('weight')", 'Sort(1)', "Sort('Unknown')", 'Sort(false)', 'Sort()', "Sort('Name', 'Weight')",
		'Select(2.5)', 'Select(2147483648)', "Select('1')", 'Select(true)', 'Select((false))', 'Select(1,)',
		"Update(1, 0, 'a', 'b')", "Update(true, '1', 'a', 'b')", "Update(true, 1, 1, 'b')", "Update(true, 1, 'a', false)",
		"Update(true,, 'a', 'b')",
		"Update(true, 0.00000000000000000000000000000000000000000000000001, 'a', 'b')",
		"Update(true, 400000000000000000000000000000000000000, 'a', 'b')", 'Select(-2147483649)',
		'Sort(&quot;Name&quot;)', "Update(true, 0, &quot;a,b&quot;, 'slot')", "Update(true, 0, 'a', &quot;slot&quot;)",
		"Update(true, +1, 'a', 'b')", "Update(true, .5, 'a', 'b')", "Update(true, 1e-4, 'a', 'b')", 'Select(+1)', 'Select(1E2)',
	])('rejects invalid arguments in %s', (statement) => {
		expect(errors(event(statement))).toHaveLength(1);
	});

	it('identifies permitted enum tokens in the diagnostic', () => {
		const [issue] = errors(event("Sort('name')"));
		expect(issue.message).toContain('Order');
		expect(issue.message).toContain('Name');
		expect(issue.message).toContain('Weight');
	});

	it('rejects unsupported XML apostrophe entities and honors token case', () => {
		expect(errors(event('Sort(&apos;Name&apos;)')).length).toBeGreaterThan(0);
		expect(errors(event('Sort(&#39;name&#39;)')).map((issue) => issue.name)).toEqual(['Sort']);
		expect(errors(event('Sort(&#34;Name&#34;)')).map((issue) => issue.name)).toEqual(['Sort']);
	});

	it('matches the runtime limits on names and strings', () => {
		expect(errors(event(`Update(true, 1, 'ok', '${'x'.repeat(1024)}')`))).toHaveLength(1);
		expect(errors(event("Update(true, 1, 'a\0b', 'gain')"))).toHaveLength(1);
	});

	it('blocks every command and write when a restricted class has no grants', () => {
		const closed = { ...schema, commands: undefined, enumTokens: undefined };
		expect(errors(event('Leave; Page = 2'), closed).map((issue) => issue.name)).toEqual(['Leave', 'Page']);
		expect(errors(event('Select(155); Items[0].Label = ev.value'), closed).map((issue) => issue.name)).toEqual(['Select', 'Items[0].Label']);
	});

	it('reports a repeated invalid call at the offending attribute', () => {
		const xml = `<body data-model="menu"><button data-event-click="Select(1)"/><button data-event-click="Select(false)"/></body>`;
		const [issue] = errors(extractBindings(xml).get('menu')!);
		expect(issue.range && xml.slice(issue.range.from, issue.range.to)).toBe('Select(false)');
	});

	it('forbids input bindings and assignments without mistaking expressions for writes', () => {
		const use = read(`<input data-value="Page"/><input data-checked="bReady"/>
			<div data-for="row : Items" data-event-click="Leave; row.Selected = false; Select(1); Page = Page + 1"/>
			<div data-if="Page == 1" data-attr-value="Page"/>`);
		expect(errors(use).map((issue) => issue.name).sort()).toEqual(['Page', 'Page', 'bReady', 'row.Selected']);
	});

	it('preserves ordinary models and previews', () => {
		const regular: Schema = { model: 'menu', fields: schema.fields, commands: { Select: ['int Index'] } };
		expect(errors(event("Page = 1; Select('1')"), regular)).toEqual([]);
		expect(errors(read('<input data-value="Page" data-checked="bReady"/>'), regular)).toEqual([]);
		expect(mockFromSchema(schema)).toEqual({ Page: 0, bReady: false, Items: [] });
	});
});
