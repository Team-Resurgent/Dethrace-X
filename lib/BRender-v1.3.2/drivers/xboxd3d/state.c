#include "drv.h"
#include <string.h>

void StateGLInit(state_all *state, void *res)
{
    state->res = res;

    StateGLInitMatrix(state);
    StateGLInitClip(state);
    StateGLInitCull(state);
    StateGLInitSurface(state);
    StateGLInitPrimitive(state);
    StateGLInitOutput(state);
    StateGLInitHidden(state);
    StateGLInitLight(state);

    state->current = state->stack;
    for(int i = 0; i < MAX_STATE_STACK; ++i)
        state->stack[i] = state->default_;
    state->lights_used = 0;
    state->rest_pending = 0;
}

void StateGLCopy(state_stack *dst, state_stack *src, uint32_t mask)
{
    /* Restrict the copy mask to the valid parts. */
    mask &= src->valid;

    /* Merge the valid mask into the destination. */
    dst->valid |= mask;

    if(mask & MASK_STATE_MATRIX)
        dst->matrix = src->matrix;

    if(mask & MASK_STATE_CLIP) {
        for(int i = 0; i < MAX_STATE_CLIP_PLANES; ++i)
            dst->clip[i] = src->clip[i];
    }

    if(mask & MASK_STATE_CULL)
        dst->cull = src->cull;

    if(mask & MASK_STATE_SURFACE)
        dst->surface = src->surface;

    if(mask & MASK_STATE_PRIMITIVE)
        dst->prim = src->prim;

    if(mask & MASK_STATE_OUTPUT)
        dst->output = src->output;

    if(mask & MASK_STATE_LIGHT)
        for(int i = 0; i < MAX_STATE_LIGHTS; ++i)
            dst->light[i] = src->light[i];
}

/*
 * As BRender's own renderers: the current state stays where it is (stack[0]), and a push saves the parts in its
 * mask (which v1db pairs with the same mask at the pop) into the next slot, for the pop to put back. Copying all of
 * it at every push (one an actor) was a fair part of the CPU's frame. The hidden-surface part, which no mask
 * names, is kept with every push.
 */
br_boolean StateGLPush(state_all *state, uint32_t mask)
{
    state_stack *slot;
    state_stack *cur = state->current;

    if(state->top >= MAX_STATE_STACK - 1)
        return BR_FALSE;

    slot = &state->stack[++state->top];
    slot->valid = 0;
    StateGLCopy(slot, cur, mask & ~MASK_STATE_MATRIX);
    state->rest_saved[state->top] = 1;
    if(mask & cur->valid & MASK_STATE_MATRIX) {
        /*
         * Only the model to view part changes as the actors are walked; the rest of the matrix part (projection,
         * environment, hither/yon) is saved here only when something is about to set it (StateGLMatrixWrite).
         */
        slot->valid |= MASK_STATE_MATRIX;
        slot->matrix.model_to_view = cur->matrix.model_to_view;
        slot->matrix.model_to_view_hint = cur->matrix.model_to_view_hint;
        state->rest_saved[state->top] = 0;
        state->rest_pending = 1;
    }
    slot->hidden = cur->hidden;
    state->save_mask[state->top] = mask;
    state->save_valid[state->top] = cur->valid & mask;
    return BR_TRUE;
}

br_boolean StateGLPop(state_all *state, uint32_t mask)
{
    state_stack *slot;
    state_stack *cur = state->current;

    if(state->top <= 0)
        return BR_FALSE;

    slot = &state->stack[state->top];
    mask &= state->save_mask[state->top];
    StateGLCopy(cur, slot, mask & ~MASK_STATE_MATRIX);
    if(mask & slot->valid & MASK_STATE_MATRIX) {
        if(state->rest_saved[state->top]) {
            cur->matrix = slot->matrix;
        } else {
            /* nothing set the rest since the push: it is still what was saved */
            cur->matrix.model_to_view = slot->matrix.model_to_view;
            cur->matrix.model_to_view_hint = slot->matrix.model_to_view_hint;
        }
    }
    cur->hidden = slot->hidden;
    /* parts first set deeper down are unset again, as they were */
    cur->valid = (cur->valid & ~mask) | (state->save_valid[state->top] & mask);
    --state->top;
    return BR_TRUE;
}

/*
 * Before anything other than the model to view multiplies sets the current matrix part: the levels pushed with the
 * matrix that haven't saved the rest of it yet take it now (it is the same as at their push, nothing having set it
 * since).
 */
void StateGLMatrixWrite(state_all *state)
{
    if(!state->rest_pending)
        return;
    for(int i = 1; i <= state->top; ++i) {
        if(!state->rest_saved[i]) {
            state_matrix *m = &state->stack[i].matrix;
            const state_matrix *c = &state->current->matrix;
            br_matrix34 mv = m->model_to_view;
            br_token mvh = m->model_to_view_hint;
            *m = *c;
            m->model_to_view = mv;
            m->model_to_view_hint = mvh;
            state->rest_saved[i] = 1;
        }
    }
    state->rest_pending = 0;
}

/* the model to view matrix with nothing pushed: where a push saved the matrix first, else the current one */
const br_matrix34 *StateGLBaseModelToView(const state_all *state)
{
    for(int i = 1; i <= state->top; ++i) {
        if(state->save_mask[i] & MASK_STATE_MATRIX)
            return &state->stack[i].matrix.model_to_view;
    }
    return &state->current->matrix.model_to_view;
}

void StateGLDefault(state_all *state, uint32_t mask)
{
    if(mask & MASK_STATE_MATRIX)
        StateGLMatrixWrite(state);
    StateGLCopy(state->current, &state->default_, mask);
}

// d3drend:state.c:452 void TemplateActions(struct state_all *state, br_token part, br_int_32 index, br_uint_32 mask)
void StateGLTemplateActions(state_all *state, uint32_t mask)
{
    // if(mask & TM_CLEAR_M2V_HINT)
    //     state->current.matrix.model_to_view_hint = BRT_NONE;
    //
    // if(mask & TM_CLEAR_V2S_HINT)
    //     state->current.matrix.view_to_screen_hint = BRT_NONE;
}

// d3drend:state.c:351 struct br_tv_template * FindStateTemplate(struct br_renderer *self, struct state_all **state,
// br_token part, br_int_32 index)
struct br_tv_template *StateGLGetStateTemplate(state_all *state, br_token part, br_int_32 index)
{
    switch(part) {
        case BRT_MATRIX:
            return state->templates.matrix;

        case BRT_CLIP:
            if(index >= MAX_STATE_CLIP_PLANES)
                return NULL;

            return state->templates.clip[index];

        case BRT_CULL:
            return state->templates.cull;

        case BRT_SURFACE:
            return state->templates.surface;

        case BRT_PRIMITIVE:
            return state->templates.prim;

        case BRT_HIDDEN_SURFACE:
            return state->templates.hidden;
        case BRT_LIGHT:
            if(index >= MAX_STATE_LIGHTS || index < 0)
                return NULL;

            if(index >= state->lights_used)
                state->lights_used = index + 1;
            return state->templates.light[index];

        case BRT_OUTPUT:
            return state->templates.output;

        case BRT_ENABLE:
        case BRT_BOUNDS:
        default:
            break;
    }

    return NULL;
}
