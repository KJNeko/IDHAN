import {useMemo} from 'react';
import type {RecordAnnotation} from '@idhan/client';
import './Annotations.css';

export interface ImageSize {
	width: number;
	height: number;
}

/** Sites store markup such as "<b>Hello</b><br>there". Only its text is ever rendered. */
function plainText(markup: string): string {
	const {body} = new DOMParser().parseFromString(markup, 'text/html');
	for (const line of body.querySelectorAll('br')) line.replaceWith('\n');
	for (const block of body.querySelectorAll('p,div')) block.append('\n');
	return body.textContent.trim();
}

function Annotation({annotation, image}: { annotation: RecordAnnotation; image: ImageSize }) {
	const {top_left_x: x, top_left_y: y, width, height} = annotation;
	const text = useMemo(() => plainText(annotation.text), [annotation.text]);
	const alignRight = x + width / 2 > image.width / 2;
	const openAbove = y + height / 2 > image.height / 2;

	return (
		<div
			className="annotation"
			role="note"
			tabIndex={0}
			style={{
				left: `${100 * x / image.width}%`,
				top: `${100 * y / image.height}%`,
				width: `${100 * width / image.width}%`,
				height: `${100 * height / image.height}%`,
			}}
		>
			<div
				className="annotation-text"
				style={{
					[alignRight ? 'right' : 'left']: 0,
					[openAbove ? 'bottom' : 'top']: '100%',
				}}
			>
				{text}
			</div>
		</div>
	);
}

/** Overlays an image shown with object-fit: contain, inside a size container. */
export function Annotations({annotations, image}: { annotations: RecordAnnotation[]; image: ImageSize }) {
	const ratio = image.width / image.height;
	return (
		<div className="annotations"
		     style={{width: `min(100cqw, 100cqh * ${ratio})`, height: `min(100cqh, 100cqw / ${ratio})`}}>
			{annotations.map((annotation, index) => (
				<Annotation key={index} annotation={annotation} image={image}/>
			))}
		</div>
	);
}
