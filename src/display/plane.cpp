/*
** plane.cpp
**
** This file is part of mkxp.
**
** Copyright (C) 2013 - 2021 Amaryllis Kulla <ancurio@mapleshrine.eu>
**
** mkxp is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 2 of the License, or
** (at your option) any later version.
**
** mkxp is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with mkxp.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "plane.h"

#include "sharedstate.h"
#include "bitmap.h"
#include "etc.h"
#include "util.h"

#include "gl-util.h"
#include "quad.h"
#include "quadarray.h"
#include "transform.h"
#include "etc-internal.h"
#include "shader.h"
#include "glstate.h"

#include "sigslot/signal.hpp"

static float fwrap(float value, float range)
{
	float res = fmod(value, range);
	return res < 0 ? res + range : res;
}

struct PlanePrivate
{
	Bitmap *bitmap;

	sigslot::connection bitmapDispCon;

	NormValue opacity;
	BlendType blendType;
	Color *color;
	Tone *tone;

	int ox, oy;
	float zoomX, zoomY;

	Scene::Geometry sceneGeo;

	bool quadSourceDirty;

	SimpleQuadArray qArray;

	EtcTemps tmp;

	sigslot::connection prepareCon;

	PlanePrivate()
	    : bitmap(0),
	      opacity(255),
	      blendType(BlendNormal),
	      color(&tmp.color),
	      tone(&tmp.tone),
	      ox(0), oy(0),
	      zoomX(1), zoomY(1),
	      quadSourceDirty(false)
	{
		prepareCon = shState->prepareDraw.connect
		        (&PlanePrivate::prepare, this);

		qArray.resize(1);
	}

	~PlanePrivate()
	{
		prepareCon.disconnect();
		
		bitmapDisposal();
	}

	void bitmapDisposal()
	{
		bitmap = 0;
		bitmapDispCon.disconnect();
	}

	void updateQuadSource()
	{
		if (gl.npot_repeat)
		{
			FloatRect srcRect;
			srcRect.x = (sceneGeo.orig.x + ox) / zoomX;
			srcRect.y = (sceneGeo.orig.y + oy) / zoomY;
			srcRect.w = sceneGeo.rect.w / zoomX;
			srcRect.h = sceneGeo.rect.h / zoomY;

			Quad::setTexRect(&qArray.vertices[0], srcRect);
			qArray.commit();

			return;
		}

		if (nullOrDisposed(bitmap))
			return;

		/* Scaled (zoomed) bitmap dimensions */
		float sw = bitmap->width()  * zoomX;
		float sh = bitmap->height() * zoomY;

		/* Plane offset wrapped by scaled bitmap dims */
		float wox = fwrap(ox, sw);
		float woy = fwrap(oy, sh);

		/* Viewport dimensions */
		int vpw = sceneGeo.rect.w;
		int vph = sceneGeo.rect.h;

		/* Amount the scaled bitmap is tiled (repeated) */
		size_t tilesX = ceil((vpw - sw + wox) / sw) + 1;
		size_t tilesY = ceil((vph - sh + woy) / sh) + 1;

		FloatRect tex = bitmap->rect();

		qArray.resize(tilesX * tilesY);

		for (size_t y = 0; y < tilesY; ++y)
			for (size_t x = 0; x < tilesX; ++x)
			{
				SVertex *vert = &qArray.vertices[(y*tilesX + x) * 4];
				FloatRect pos(x*sw - wox, y*sh - woy, sw, sh);

				Quad::setTexPosRect(vert, tex, pos);
			}

		qArray.commit();
	}

	void prepare()
	{
		if (nullOrDisposed(bitmap))
			return;
		
		if (quadSourceDirty)
		{
			updateQuadSource();
			quadSourceDirty = false;
		}
	}
};

Plane::Plane(Viewport *viewport)
    : ViewportElement(viewport)
{
	p = new PlanePrivate();

	onGeometryChange(scene->getGeometry());
}

DEF_ATTR_RD_SIMPLE(Plane, Bitmap,    Bitmap*, p->bitmap)
DEF_ATTR_RD_SIMPLE(Plane, OX,        int,     p->ox)
DEF_ATTR_RD_SIMPLE(Plane, OY,        int,     p->oy)
DEF_ATTR_RD_SIMPLE(Plane, ZoomX,     float,   p->zoomX)
DEF_ATTR_RD_SIMPLE(Plane, ZoomY,     float,   p->zoomY)
DEF_ATTR_RD_SIMPLE(Plane, BlendType, int,     p->blendType)

DEF_ATTR_SIMPLE(Plane, Opacity,   int,     p->opacity)
DEF_ATTR_SIMPLE(Plane, Color,     Color&, *p->color)
DEF_ATTR_SIMPLE(Plane, Tone,      Tone&,  *p->tone)

Plane::~Plane()
{
	dispose();
}

void Plane::setBitmap(Bitmap *value)
{
	guardDisposed();

	p->bitmap = value;

	p->bitmapDispCon.disconnect();

	if (nullOrDisposed(value))
	{
		p->bitmap = 0;
		return;
	}

	p->bitmapDispCon = value->wasDisposed.connect(&PlanePrivate::bitmapDisposal, p);
}

void Plane::setOX(int value)
{
	guardDisposed();

	if (p->ox == value)
	        return;

	p->ox = value;
	p->quadSourceDirty = true;
}

void Plane::setOY(int value)
{
	guardDisposed();

	if (p->oy == value)
	        return;

	p->oy = value;
	p->quadSourceDirty = true;
}

void Plane::setZoomX(float value)
{
	guardDisposed();

	if (p->zoomX == value)
	        return;

	p->zoomX = value;
	p->quadSourceDirty = true;
}

void Plane::setZoomY(float value)
{
	guardDisposed();

	if (p->zoomY == value)
	        return;

	p->zoomY = value;
	p->quadSourceDirty = true;
}

void Plane::setBlendType(int value)
{
	guardDisposed();

	switch (value)
	{
	default :
	case BlendNormal :
		p->blendType = BlendNormal;
		return;
	case BlendAddition :
		p->blendType = BlendAddition;
		return;
	case BlendSubstraction :
		p->blendType = BlendSubstraction;
		return;
	}
}

void Plane::initDynAttribs()
{
	p->color = new Color;
	p->tone = new Tone;
}

void Plane::draw()
{
	if (nullOrDisposed(p->bitmap))
		return;

	if (!p->opacity)
		return;

	ShaderBase *base;

	if (p->color->hasEffect() || p->tone->hasEffect() || p->opacity != 255)
	{
		PlaneShader &shader = shState->shaders().plane;

		shader.bind();
		shader.applyViewportProj();
		shader.setTranslation(Vec2i());
		shader.setTone(p->tone->norm);
		shader.setColor(p->color->norm);
		shader.setFlash(Vec4());
		shader.setOpacity(p->opacity.norm);

		base = &shader;
	}
	else
	{
		SimpleShader &shader = shState->shaders().simple;

		shader.bind();
		shader.applyViewportProj();
		shader.setTranslation(Vec2i());

		base = &shader;
	}

	glState.blendMode.pushSet(p->blendType);

	Bitmap *drawBm = p->bitmap->hasHires() ? p->bitmap->getHires() : p->bitmap;
	if (drawBm->isPaged())
	{
		if (p->zoomX != 0 && p->zoomY != 0)
		{
			const int bmW = drawBm->width();
			const int bmH = drawBm->height();
			const bool flipX = p->zoomX < 0;
			const bool flipY = p->zoomY < 0;
			const float sw = p->bitmap->width() * fabsf(p->zoomX);
			const float sh = p->bitmap->height() * fabsf(p->zoomY);
			const float effZoomX = (bmW > 0) ? (sw / (float)bmW) : 0.0f;
			const float effZoomY = (bmH > 0) ? (sh / (float)bmH) : 0.0f;
			const float wox = fwrap((float)(p->sceneGeo.orig.x + p->ox), sw);
			const float woy = fwrap((float)(p->sceneGeo.orig.y + p->oy), sh);
			const int vpw = p->sceneGeo.rect.w;
			const int vph = p->sceneGeo.rect.h;
			const float vx0 = (float)p->sceneGeo.rect.x;
			const float vy0 = (float)p->sceneGeo.rect.y;

			if (vpw > 0 && vph > 0 && sw > 0 && sh > 0 && effZoomX > 0 && effZoomY > 0)
			{
				const int tilesX = (int)ceilf((vpw - sw + wox) / sw) + 1;
				const int tilesY = (int)ceilf((vph - sh + woy) / sh) + 1;

				glState.scissorTest.pushSet(true);
				glState.scissorBox.push();
				glState.scissorBox.setIntersect(p->sceneGeo.rect);

				Quad &q = shState->gpQuad();
				const BitmapPageGrid &grid = drawBm->pageGrid();

				for (int ty = 0; ty < tilesY; ++ty)
				{
					float tileY = ty * sh - woy;
					float visY0 = std::max(0.0f, tileY);
					float visY1 = std::min((float)vph, tileY + sh);
					if (visY1 <= visY0)
						continue;

					int srcY0 = flipY
						? clamp((int)floorf((float)bmH - (visY1 - tileY) / effZoomY), 0, bmH)
						: clamp((int)floorf((visY0 - tileY) / effZoomY), 0, bmH);
					int srcY1 = flipY
						? clamp((int)ceilf((float)bmH - (visY0 - tileY) / effZoomY), 0, bmH)
						: clamp((int)ceilf((visY1 - tileY) / effZoomY), 0, bmH);
					if (srcY1 <= srcY0)
						continue;

					for (int tx = 0; tx < tilesX; ++tx)
					{
						float tileX = tx * sw - wox;
						float visX0 = std::max(0.0f, tileX);
						float visX1 = std::min((float)vpw, tileX + sw);
						if (visX1 <= visX0)
							continue;

						int srcX0 = flipX
							? clamp((int)floorf((float)bmW - (visX1 - tileX) / effZoomX), 0, bmW)
							: clamp((int)floorf((visX0 - tileX) / effZoomX), 0, bmW);
						int srcX1 = flipX
							? clamp((int)ceilf((float)bmW - (visX0 - tileX) / effZoomX), 0, bmW)
							: clamp((int)ceilf((visX1 - tileX) / effZoomX), 0, bmW);
						if (srcX1 <= srcX0)
							continue;

						grid.forEachSlice(srcX0, srcY0, srcX1 - srcX0, srcY1 - srcY0, [&](const BitmapPageSlice &s) {
							drawBm->bindPageTex(s.pageIndex, *base);
							FloatRect texRect((float)s.localRect.x,
							                  (float)s.localRect.y,
							                  (float)s.localRect.w,
							                  (float)s.localRect.h);
							if (flipX)
								texRect = texRect.hFlipped();
							if (flipY)
								texRect = FloatRect(texRect.x, texRect.y + texRect.h, texRect.w, -texRect.h);
							float posX = flipX
								? (vx0 + tileX + (float)(bmW - (s.globalRect.x + s.globalRect.w)) * effZoomX)
								: (vx0 + tileX + (float)s.globalRect.x * effZoomX);
							float posY = flipY
								? (vy0 + tileY + (float)(bmH - (s.globalRect.y + s.globalRect.h)) * effZoomY)
								: (vy0 + tileY + (float)s.globalRect.y * effZoomY);
							FloatRect posRect(posX, posY,
							                  (float)s.globalRect.w * effZoomX,
							                  (float)s.globalRect.h * effZoomY);
							q.setTexPosRect(texRect, posRect);
							q.draw();
						});
					}
				}

				glState.scissorBox.pop();
				glState.scissorTest.pop();
			}
		}

		glState.blendMode.pop();
		return;
	}

	p->bitmap->bindTex(*base);

	if (gl.npot_repeat)
		TEX::setRepeat(true);

	p->qArray.draw();

	if (gl.npot_repeat)
		TEX::setRepeat(false);

	glState.blendMode.pop();
}

void Plane::onGeometryChange(const Scene::Geometry &geo)
{
	if (gl.npot_repeat)
		Quad::setPosRect(&p->qArray.vertices[0], FloatRect(geo.rect));

	p->sceneGeo = geo;
	p->quadSourceDirty = true;
}

void Plane::releaseResources()
{
	unlink();

	delete p;
}
