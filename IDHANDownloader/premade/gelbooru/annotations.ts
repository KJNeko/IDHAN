import {XMLParser} from "fast-xml-parser";
import * as z from "zod";
import type {Annotation} from "../packages/sdk/annotations.js";

const parser = new XMLParser({
	ignoreAttributes: false,
	attributeNamePrefix: "",
	isArray: name => name === "note",
	parseTagValue: false,
});

const coordinate = z.string().regex(/^-?\d+$/).transform(Number).pipe(z.int32());
const note = z.object({
	x: coordinate,
	y: coordinate,
	width: coordinate,
	height: coordinate,
	body: z.string(),
	is_active: z.enum(["true", "false", "1", "0"]).optional(),
});
const envelope = z.object({
	notes: z.union([z.literal(""), z.object({note: z.array(note).optional()})]),
});

export function parseAnnotations(xml: string): Annotation[] {
	const {notes} = envelope.parse(parser.parse(xml));
	if (notes === "") return [];
	return (notes.note ?? [])
	.filter(entry => entry.is_active !== "false" && entry.is_active !== "0")
	.map(entry => ({
		top_left_x: entry.x,
		top_left_y: entry.y,
		width: entry.width,
		height: entry.height,
		text: entry.body,
	}));
}
