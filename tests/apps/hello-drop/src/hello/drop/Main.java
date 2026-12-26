package hello.drop;

import android.app.Activity;
import android.content.ClipData;
import android.os.Bundle;
import android.text.Editable;
import android.text.TextWatcher;
import android.view.DragEvent;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.InputStream;
import java.security.MessageDigest;

/** tests/vm/dnd.py: the top half logs what is dropped on its OnDragListener; the bottom half is a plain EditText (the framework's own drop). */
public class Main extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        TextView zone = new TextView(this);
        zone.setText("drop here");
        zone.setOnDragListener((v, e) -> {
            if (e.getAction() == DragEvent.ACTION_DRAG_STARTED) System.out.println("[hello-drop] started " + e.getClipDescription());
            if (e.getAction() == DragEvent.ACTION_DRAG_LOCATION) System.out.println("[hello-drop] location " + (int) e.getX() + "," + (int) e.getY());
            if (e.getAction() == DragEvent.ACTION_DROP) log(e.getClipData());
            if (e.getAction() == DragEvent.ACTION_DRAG_ENDED) System.out.println("[hello-drop] ended taken=" + e.getResult());
            return true;
        });
        TextView other = new TextView(this);  // a second window of the app, shown while dragging
        other.setText("popup");
        other.setBackgroundColor(android.graphics.Color.YELLOW);
        android.widget.PopupWindow popup = new android.widget.PopupWindow(other, 200, 100);
        other.setOnDragListener((v, e) -> {
            if (e.getAction() == DragEvent.ACTION_DROP) System.out.println("[hello-drop] popup got " + e.getClipData().getItemAt(0).getText());
            if (e.getAction() == DragEvent.ACTION_DRAG_ENDED) v.post(popup::dismiss);
            return true;
        });
        zone.setOnLongClickListener(v -> { popup.showAtLocation(v, android.view.Gravity.TOP | android.view.Gravity.LEFT, 100, 200); return v.startDragAndDrop(android.content.ClipData.newPlainText("l", "local drag"), new android.view.View.DragShadowBuilder(v) {  // a magenta square, for the screenshot check
            @Override public void onProvideShadowMetrics(android.graphics.Point size, android.graphics.Point touch) { size.set(48, 48); touch.set(24, 24); }
            @Override public void onDrawShadow(android.graphics.Canvas canvas) { canvas.drawColor(android.graphics.Color.MAGENTA); }
        }, "local", android.view.View.DRAG_FLAG_GLOBAL); });
        EditText edit = new EditText(this);
        edit.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void onTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void afterTextChanged(Editable s) { System.out.println("[hello-drop] edit=" + s); }
        });
        LinearLayout all = new LinearLayout(this);
        all.setOrientation(LinearLayout.VERTICAL);
        all.addView(zone, new LinearLayout.LayoutParams(-1, 0, 1));
        all.addView(edit, new LinearLayout.LayoutParams(-1, 0, 1));
        setContentView(all);
        System.out.println("[hello-drop] ready");
    }

    private void log(ClipData clip) {
        for (int i = 0; i < clip.getItemCount(); i++) {
            ClipData.Item item = clip.getItemAt(i);
            String file = "";
            if (item.getUri() != null) try (InputStream in = getContentResolver().openInputStream(item.getUri())) {
                byte[] b = in.readAllBytes();
                StringBuilder sha = new StringBuilder();
                for (byte x : MessageDigest.getInstance("SHA-1").digest(b)) sha.append(String.format("%02x", x));
                file = " type=" + getContentResolver().getType(item.getUri()) + " len=" + b.length + " sha=" + sha;
            } catch (Exception e) {
                file = " error " + e;
            }
            System.out.println("[hello-drop] item " + i + " text=" + item.getText() + " html=" + item.getHtmlText() + file);
        }
    }
}
