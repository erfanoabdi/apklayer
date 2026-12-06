package apklayer.tools;

import java.util.concurrent.atomic.AtomicInteger;
import org.objectweb.asm.tree.MethodNode;
import org.robolectric.internal.bytecode.ClassInstrumentor;
import org.robolectric.internal.bytecode.MutableClass;
import org.robolectric.internal.bytecode.RobolectricGeneratorAdapter;

/**
 * Robolectric's instrumentor, except that a delegator (the method under its original name, and a constructor's call of __constructor__) of a
 * method no shadow can take ({@link ShadowIndex#direct}) calls the renamed original directly instead of through invokedynamic: the sandbox's
 * bootstrap would link that call site to the same original for good (ShadowWrangler finds no shadow method; robolectric patch 0023), so the
 * behaviour is the same, without the call site, its bootstrap at the first call and the method handle frames under C1. The $$robo$$ originals
 * stay as they are (reflectors' @Direct calls and Shadow.directlyOn use them). Methods a shadow may take keep invokedynamic.
 */
final class DirectCallInstrumentor extends ClassInstrumentor {
    private final ShadowIndex index;
    private final boolean enabled;
    final AtomicInteger direct = new AtomicInteger(), dynamic = new AtomicInteger();

    DirectCallInstrumentor(ShadowIndex index, boolean enabled) {
        this.index = index;
        this.enabled = enabled;
    }

    @Override
    protected void generateClassHandlerCall(MutableClass mutableClass, MethodNode originalMethod, String originalMethodName,
                                            RobolectricGeneratorAdapter generator, boolean isNativeMethod) {
        if (!enabled || !index.direct(mutableClass.getName(), originalMethodName, isNativeMethod)) {
            dynamic.incrementAndGet();
            super.generateClassHandlerCall(mutableClass, originalMethod, originalMethodName, generator, isNativeMethod);
            return;
        }
        direct.incrementAndGet();
        generator.invokeMethod(mutableClass.getClassType().getInternalName(), originalMethod);  // this (unless static), the arguments
        generator.returnValue();
    }
}
